/*

bcm-ex - the codec: the coder, the three models, the CRC, the x86 detection
and the BWT calls. No globals and no FILE*: the command line (bcm.cpp, cli.h)
and the library (bcmex.cpp) both use it, and any number of coders can run at
once on different threads.

Copyright (C) 2008-2021 Ilya Muravyov (BCM 1.65), changes Copyright (C) 2026
Yade Wira Bravo. Licensed under the Apache License, Version 2.0.

*/

#ifndef BCM_CODEC_H
#define BCM_CODEC_H

#include "platform.h"

#include <errno.h>
#include <limits.h>
#include <stdarg.h>

#include <string>

// Threads come from OpenMP, here and inside libsais (built with
// -DLIBSAIS_OPENMP). Without OpenMP everything runs on one thread.
#if defined(_OPENMP) && !defined(LIBSAIS_OPENMP)
#define LIBSAIS_OPENMP // declares the libsais_*_omp functions
#endif
#include "libsais.h"
#if defined(_OPENMP)
#include <omp.h>
#endif

#include "x86f.h"

typedef unsigned char U8;
typedef unsigned short U16;
typedef unsigned int U32;
typedef unsigned long long U64;
typedef signed long long S64;

#define BCM_ID 0x214D4342 // "BCM!"  (BCM 1.x; read-only in bcm-ex 2)
#define BCM2_ID 0x324D4342 // "BCM2" (bcm-ex 2 format)

// Container version 2:
//
//   "BCM2"  4 bytes
//   flags   1 byte    bit 0: an x86 BCJ filter was applied to each block
//                     bit 1: LZP was applied to each block
//   method  1 byte    0: BCM's model (bcm 1.x, bcm-ex 2.0)
//                     1: logistic mixing, fast (bcm-ex 2.1, cm1.h)
//                     2: logistic mixing, strong (bcm-ex 2.1, cm2.h)
//   block   4 bytes   block size in bytes, little-endian
//
// Then the same arithmetic-coded stream as 1.x: per block the length, the BWT
// index and the bytes, ending with a zero length and the CRC-32 of the whole
// input. Keeping the block layout identical means the existing model, encoder
// and decoder are reused unchanged; what v2 adds is the filter stage in front
// and a header that says so. The method byte picks the model that codes the
// bytes; the block layout is the same for all of them.

#define BCM2_FLAG_X86 1
#define BCM2_FLAG_LZP 2

#define BCM_MAX_BLOCK_MB 2047

// Errors. The codec never exits by itself: it throws BcmError, and the command
// line reports the file and goes on with the next one. code 1: the file could
// not be processed (missing, damaged, refused, disk full); code 3: an internal
// error, which is a bug. Nothing throws on a worker thread: the code that runs
// in an OpenMP section only sets flags, checked after the section.
struct BcmError
{
    std::string msg;
    int code;
    BcmError(const std::string& m, int c): msg(m), code(c) {}
};

// Out of memory: an ordinary error to the command line (it catches BcmError),
// told apart by the library (bcmex_decompress returns -2).
struct BcmNoMemory: BcmError
{
    explicit BcmNoMemory(const std::string& m): BcmError(m, 1) {}
};

static inline std::string Format(const char* fmt, va_list ap)
{
    char buf[1024];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    return std::string(buf);
}

#if defined(__GNUC__)
__attribute__((noreturn, format(printf, 1, 2)))
#endif
static inline void Fail(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const std::string m=Format(fmt, ap);
    va_end(ap);
    throw BcmError(m, 1);
}

// "Read error: <strerror>" for the current errno.
#if defined(__GNUC__)
__attribute__((noreturn))
#endif
static inline void FailErrno(const char* what)
{
    Fail("%s: %s", what, strerror(errno));
}

// Unaligned little-endian load. A plain pointer cast is undefined behaviour in
// C++ and faults on strict-alignment targets; compilers turn this into one load.

static inline U32 LoadU32LE(const U8* p)
{
    return U32(p[0])|(U32(p[1])<<8)|(U32(p[2])<<16)|(U32(p[3])<<24);
}

// The coder's byte I/O. The coder moves one byte at a time; this buffers it
// and hands whole chunks to a sink or takes them from a source, so the same
// coder writes to a file (the command line) or to memory (the library,
// bcmex.h). Every coder has its own, so several can run at once on different
// threads. The sink and the source may run on a worker thread: they report a
// failure instead of throwing, and the caller checks it (CheckOut, CheckIn).
struct ByteIO
{
    // Output. write() returns 0, or an errno; after a failure nothing more is
    // written.
    int (*write)(void* ctx, const U8* p, size_t n);
    void* wctx;
    U8 obuf[1<<16];
    size_t opos;
    int out_bad;

    // Input. read() returns the number of bytes read, 0 at the end; it sets
    // *err on a read error.
    size_t (*read)(void* ctx, U8* p, size_t cap, int* err);
    void* rctx;
    U8 ibuf[1<<16];
    size_t ipos;
    size_t ilen;
    S64 iread;     // bytes the coder has read, for the progress
    int eof_reads;
    int in_bad;    // 1: read error, 2: input ended long before the stream

    ByteIO(): write(NULL), wctx(NULL), opos(0), out_bad(0),
              read(NULL), rctx(NULL), ipos(0), ilen(0), iread(0), eof_reads(0), in_bad(0) {}

    void FlushOut()
    {
        if (opos && !out_bad)
            out_bad=write(wctx, obuf, opos);
        opos=0;
    }

    void Put(int c)
    {
        obuf[opos++]=U8(c);
        if (opos==sizeof(obuf))
            FlushOut();
    }

    // Returns the next byte, or EOF past the end of the input like getc. A
    // valid stream is read to its last byte and at most a few bytes past it
    // (see DecodeBit); a truncated one, or a damaged length, would otherwise
    // make the decoder run on for as many bytes as the block claims, so in_bad
    // is set and the decoder stops at its next check.
    int Refill()
    {
        int err=0;
        ilen=read(rctx, ibuf, sizeof(ibuf), &err);
        ipos=0;
        iread+=S64(ilen);
        if (!ilen)
        {
            if (err)
                in_bad=1;
            else if (++eof_reads>1024)
                in_bad=2;
            return EOF;
        }
        return ibuf[ipos++];
    }

    int Get()
    {
        return ipos<ilen? ibuf[ipos++]: Refill();
    }

    void CheckOut() const
    {
        if (out_bad)
            Fail("Write error: %s", strerror(out_bad));
    }

    void CheckIn() const
    {
        if (in_bad==1)
            Fail("Read error");
        if (in_bad)
            Fail("Unexpected end of file");
    }
};

struct Encoder
{
    U32 low;
    U32 high;
    U32 code;
    ByteIO* io; // set by the caller before the first bit

    Encoder()
    {
        low=0;
        high=0xFFFFFFFF;
        code=0;
        io=NULL;
    }

    void Flush()
    {
        for (int i=0; i<4; ++i)
        {
            io->Put(low>>24);
            low<<=8;
        }
        io->FlushOut();
    }

    void Init()
    {
        for (int i=0; i<4; ++i)
            code=(code<<8)|io->Get();
    }

    template<int P_LOG>
    void EncodeBit(int bit, U32 p)
    {
        const U32 mid=low+((U64(high-low)*p)>>P_LOG);

        if (bit)
            high=mid;
        else
            low=mid+1;

        // Renormalize
        while ((low^high)<(1<<24))
        {
            io->Put(low>>24);
            low<<=8;
            high=(high<<8)|255;
        }
    }

    template<int P_LOG>
    int DecodeBit(U32 p)
    {
        const U32 mid=low+((U64(high-low)*p)>>P_LOG);

        const int bit=(code<=mid);
        if (bit)
            high=mid;
        else
            low=mid+1;

        // Renormalize. At the very end of a stream this reads past the last
        // byte the encoder wrote; that is harmless and is what bcm 1.65 does,
        // so it must not be turned into an error here.
        while ((low^high)<(1<<24))
        {
            low<<=8;
            high=(high<<8)|255;
            code=(code<<8)|io->Get();
        }

        return bit;
    }
};

template<int RATE>
struct Counter
{
    U16 p;

    Counter()
    {
        p=1<<15; // 0.5
    }

    void Update1()
    {
        p+=(p^0xFFFF)>>RATE;
    }

    void Update0()
    {
        p-=p>>RATE;
    }
};

struct CM: Encoder
{
    Counter<2> counter0[256];
    Counter<4> counter1[256][256];
    Counter<6> counter2[2][256][17];
    int run;
    int c1;
    int c2;

    CM()
    {
        run=0;
        c1=0;
        c2=0;

        for (int i=0; i<2; ++i)
        {
            for (int j=0; j<256; ++j)
            {
                for (int k=0; k<=16; ++k)
                    counter2[i][j][k].p=(k<<12)-(k==16);
            }
        }
    }

    void Put32(U32 x)
    {
        for (U32 i=1U<<31; i>0; i>>=1)
            EncodeBit<1>(x&i, 1); // p=0.5
    }

    U32 Get32()
    {
        U32 x=0;
        for (int i=0; i<32; ++i)
            x+=x+DecodeBit<1>(1); // p=0.5

        return x;
    }

    void Put(int c)
    {
        const int f=(run>2);

        int ctx=1;
        for (int i=128; i>0; i>>=1)
        {
            const int p0=counter0[ctx].p;
            const int p1=counter1[c1][ctx].p;
            const int p2=counter1[c2][ctx].p;
            const int p=(((p0+p1)*7)+p2+p2)>>4;

            // SSE with linear interpolation
            const int j=p>>12;
            const int x1=counter2[f][ctx][j].p;
            const int x2=counter2[f][ctx][j+1].p;
            const int ssep=x1+(((x2-x1)*(p&4095))>>12);

            if (c&i)
            {
                EncodeBit<18>(1, p+ssep+ssep+ssep);

                counter0[ctx].Update1();
                counter1[c1][ctx].Update1();
                counter2[f][ctx][j].Update1();
                counter2[f][ctx][j+1].Update1();

                ctx+=ctx+1;
            }
            else
            {
                EncodeBit<18>(0, p+ssep+ssep+ssep);

                counter0[ctx].Update0();
                counter1[c1][ctx].Update0();
                counter2[f][ctx][j].Update0();
                counter2[f][ctx][j+1].Update0();

                ctx+=ctx;
            }
        }

        c2=c1;
        c1=ctx-256;

        if (c1==c2)
            ++run;
        else
            run=0;
    }

    int Get()
    {
        const int f=(run>2);

        int ctx=1;
        while (ctx<256)
        {
            const int p0=counter0[ctx].p;
            const int p1=counter1[c1][ctx].p;
            const int p2=counter1[c2][ctx].p;
            const int p=(((p0+p1)*7)+p2+p2)>>4;

            // SSE with linear interpolation
            const int j=p>>12;
            const int x1=counter2[f][ctx][j].p;
            const int x2=counter2[f][ctx][j+1].p;
            const int ssep=x1+(((x2-x1)*(p&4095))>>12);

            if (DecodeBit<18>(p+ssep+ssep+ssep))
            {
                counter0[ctx].Update1();
                counter1[c1][ctx].Update1();
                counter2[f][ctx][j].Update1();
                counter2[f][ctx][j+1].Update1();

                ctx+=ctx+1;
            }
            else
            {
                counter0[ctx].Update0();
                counter1[c1][ctx].Update0();
                counter2[f][ctx][j].Update0();
                counter2[f][ctx][j+1].Update0();

                ctx+=ctx;
            }
        }

        c2=c1;
        c1=ctx-256;

        if (c1==c2)
            ++run;
        else
            run=0;

        return c1;
    }
};

struct CRC
{
    U32 tab[8][256];
    U32 crc;

    CRC()
    {
        for (int i=0; i<256; ++i)
        {
            U32 x=i;
            for (int j=0; j<8; ++j)
                x=(x>>1)^(0xEDB88320&-int(x&1));
            tab[0][i]=x;
        }
        for (int i=0; i<256; ++i)
        {
            tab[1][i]=(tab[0][i]>>8)^tab[0][tab[0][i]&255];
            tab[2][i]=(tab[1][i]>>8)^tab[0][tab[1][i]&255];
            tab[3][i]=(tab[2][i]>>8)^tab[0][tab[2][i]&255];
            tab[4][i]=(tab[3][i]>>8)^tab[0][tab[3][i]&255];
            tab[5][i]=(tab[4][i]>>8)^tab[0][tab[4][i]&255];
            tab[6][i]=(tab[5][i]>>8)^tab[0][tab[5][i]&255];
            tab[7][i]=(tab[6][i]>>8)^tab[0][tab[6][i]&255];
        }
        crc=0xFFFFFFFF;
    }

    U32 operator()() const
    {
        return crc^0xFFFFFFFF;
    }

    void Reset()
    {
        crc=0xFFFFFFFF;
    }

    void Update(const U8* s, int n)
    {
        U32 x=crc;
        while (n>=8)
        {
            const U32 a=LoadU32LE(s);
            const U32 t=LoadU32LE(s+4);
            x^=a;
            x=tab[0][t>>24]
              ^tab[1][(t>>16)&255]
              ^tab[2][(t>>8)&255]
              ^tab[3][t&255]
              ^tab[4][x>>24]
              ^tab[5][(x>>16)&255]
              ^tab[6][(x>>8)&255]
              ^tab[7][x&255];
            s+=8;
            n-=8;
        }
        while (n--)
            x=(x>>8)^tab[0][(x^*s++)&255];
        crc=x;
    }
};

template<typename T>
inline T* MemAlloc(size_t n)
{
    // malloc(0) may return NULL, which is not an error.
    if (!n)
        n=1;

    T* p=reinterpret_cast<T*>(malloc(n*sizeof(T)));
    if (!p)
    {
        char m[96];
        snprintf(m, sizeof(m), "Out of memory (%.0f MB more were needed)",
                 double(n)*sizeof(T)/1e6);
        throw BcmNoMemory(m);
    }
    return p;
}

#include "cm1.h"
#include "cm2.h"

// Does this input look like machine code in a way that the filter pays off?
//
// Measured on Silesia: the filter rewrites 9.4% of ooffice (a Windows DLL) and
// 0.24% of mozilla (a tar of mixed files, where it costs 0.4%). Counting the
// bytes the filter would actually rewrite separates the two cleanly, and it is
// one pass over one block.
static inline bool LooksLikeX86(const U8* buf, int n)
{
    // A PE, ELF or Mach-O header is decisive on its own.
    if (n>=4)
    {
        const U8* b=buf;
        if (b[0]=='M' && b[1]=='Z') return true;
        if (b[0]==0x7F && b[1]=='E' && b[2]=='L' && b[3]=='F') return true;
        if (n>=8)
        {
            const U32 m=LoadU32LE(b);
            if (m==0xFEEDFACE || m==0xFEEDFACF || m==0xCFFAEDFE ||
                m==0xCAFEBABE || m==0xBEBAFECA) return true;
        }
    }

    U8* copy=MemAlloc<U8>(size_t(n? n: 1));
    memcpy(copy, buf, size_t(n));
    uint32_t st=0;
    st=bcmext::X86Convert(copy, size_t(n), 0, st, true);

    int changed=0;
    for (int i=0; i<n; ++i)
        if (copy[i]!=buf[i])
            ++changed;
    free(copy);

    // Above ~1% the filter is rewriting real code and pays off; below it is
    // noise. Verified against the whole Silesia corpus.
    return n>0 && changed*100>n;
}

// libsais computes the same forward and inverse BWT with any number of
// threads; threads>1 needs a build with OpenMP and is 1 otherwise.
static inline int Bwt(U8* buf, int* sa, int n, int threads)
{
#if defined(_OPENMP)
    if (threads>1)
        return libsais_bwt_omp(buf, buf, sa, n, 0, NULL, threads);
#endif
    (void)threads;
    return libsais_bwt(buf, buf, sa, n, 0, NULL);
}

// a has room for n+1 entries. libsais checks idx (1..n) itself; freq must be
// the true byte counts of buf, which the caller counts as it decodes.
static inline int Unbwt(U8* buf, int* a, int n, const int* freq, int idx, int threads)
{
#if defined(_OPENMP)
    if (threads>1)
        return libsais_unbwt_omp(buf, buf, a, n, freq, idx, threads);
#endif
    (void)threads;
    return libsais_unbwt(buf, buf, a, n, freq, idx);
}

#endif // BCM_CODEC_H
