/*

BCM - A BWT-based file compressor

Copyright (C) 2008-2021 Ilya Muravyov

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.

*/

/*

bcm-ex - the extended line of BCM.

Modified work: based on BCM 1.65 by Ilya Muravyov
(https://github.com/FS-make-simple/bcm), changes Copyright (C) 2026 Yade Wira
Bravo. The list of changes is in the README and in the wiki
(History page); this file was changed as part of that work.

The compression model, the arithmetic coder and the stream layout are BCM
1.65's, unchanged: a file written here decodes with bcm 1.65 and the other way
round, and for the same input and block size both write the same bytes.

What this line adds is everything around the model: the build works on the
supported targets (see platform.h), the command line handles stdin, stdout,
verification and long options, damaged and truncated streams are rejected
instead of trusted, and the input timestamps are restored safely.

*/

#include "codec.h"

#include <chrono>

#define BCM_EX_VERSION "2.3.1"

// The file the command line is working on.
static FILE* in;
static FILE* out;

static CRC crc;

// The stream header is little-endian and is written byte by byte, so a build on
// any host writes the same four bytes.

static void WriteU32LE(FILE* f, U32 x)
{
    U8 b[4];
    b[0]=U8(x);
    b[1]=U8(x>>8);
    b[2]=U8(x>>16);
    b[3]=U8(x>>24);
    if (fwrite(b, 1, 4, f)!=4)
        FailErrno("Write error");
}

// x86 filter policy: -1 = always off, 0 = decide from the data, 1 = always on.
static int g_x86_mode=0;

// Decides from the first block of a seekable file and puts the position back.
static bool LooksLikeX86(FILE* f, int bsize)
{
    const S64 pos=bcm_ftell(f);
    if (pos<0)
        return false; // a pipe: do not guess, stay compatible

    U8* buf=MemAlloc<U8>(size_t(bsize));
    const int n=int(fread(buf, 1, size_t(bsize), f));
    bool looks=false;
    try
    {
        looks=LooksLikeX86(buf, n);
    }
    catch (...)
    {
        free(buf);
        throw;
    }
    free(buf);

    if (bcm_fseek(f, pos, SEEK_SET))
        FailErrno("Seek error");
    clearerr(f);
    return looks;
}

// Hooks the command line fills in (cli.h). Progress may be called from a worker
// thread: it only reads its argument and writes to stderr. CheckCancel runs on
// the main thread between blocks.
static void Progress(S64 done);
static void CheckCancel();

static int g_test=0;          // decompress and verify, write nothing
static FILE* g_cmp=NULL;      // when set, decoded bytes are compared with it
static S64 g_max_output=-1;   // --max-output, -1: no limit
static S64 g_max_memory=-1;   // --max-memory, -1: no limit
static S64 g_model_memory=0;  // the decoder's tables, for --max-memory
static S64 g_total=-1;        // the size the progress counts against
static S64 g_in_size=0;       // bytes compressed by the last Compress
static S64 g_out_size=0;      // bytes decoded by the last Decompress

// Every file starts from the same state.
static void ResetCoder()
{
    g_in_size=0;
    g_out_size=0;
    crc.Reset();
}

// Threads (-j#). libsais computes the same forward and inverse BWT with any
// number of threads, and the model always runs on one thread over the blocks
// in order, so the output never depends on the thread count.
//
// With two or more threads, and an input of more than one block, the BWT of
// the next block (or the inverse BWT of the previous one) also runs while the
// model codes the current block, on the other threads. That costs one more
// block buffer.
#define BCM_DEFAULT_THREADS 4
#define BCM_AUTO_THREADS 8 // the most -j0 uses
static int g_threads=-1; // -1: not set on the command line, 0: -j0

// The coder's sink and source for the command line: `out` and `in`. They may
// run on an OpenMP worker, so they only report errors (see ByteIO).
static int WriteOut(void*, const U8* p, size_t n)
{
    return fwrite(p, 1, n, out)==n? 0: (errno? errno: EIO);
}

static size_t ReadIn(void*, U8* p, size_t cap, int* err)
{
    const size_t n=fread(p, 1, cap, in);
    if (!n && ferror(in))
        *err=1;
    return n;
}

// Is there more input? Works on pipes too.
static bool MoreInput()
{
    const int c=getc(in);
    if (c==EOF)
        return false;
    ungetc(c, in);
    return true;
}

// The model is created after the first block's BWT, and the suffix array is
// released once the last block is transformed: a file of one block never holds
// both the BWT's array and the model's tables.
template<class M>
static void Compress(int bsize, uint32_t filter)
{
    const bool use_x86 = (filter & BCM2_FLAG_X86) != 0;
    uint32_t x86_state = 0;
    S64 flen=-1;

    if (bcm_fseek(in, 0, SEEK_END)==0)
    {
        flen=bcm_ftell(in);
        if (flen<0)
            FailErrno("Seek error");
        rewind(in);
    }
    else
    {
        // Not seekable (a pipe): keep the configured block size.
        clearerr(in);
    }

    if (flen>=0 && bsize>flen)
        bsize=int(flen);

    U8* buf[2]={NULL, NULL}; // the second one only when two blocks overlap
    int* ptr=NULL;
    M* cm=NULL;
    ByteIO* io=NULL;
    // Whatever happens, an error included, the buffers and the model go.
    struct Release
    {
        U8** b; int** p; M** m; ByteIO** io;
        ~Release() { free(b[0]); free(b[1]); free(*p); delete *m; delete *io; }
    } release={buf, &ptr, &cm, &io};
    (void)release;

    io=new ByteIO;
    io->write=WriteOut;

    buf[0]=MemAlloc<U8>(size_t(bsize));
    S64 block_off=0;
    bool more=true;
    int bwt_err=0;
    g_total=flen;

    // Reads the next block into b, filters and transforms it. Returns its
    // length, 0 at the end of the input; *idx is the BWT index. It touches only
    // `in`, the CRC, the filter state and the suffix array, so it can run
    // while the model codes the previous block.
    auto prepare=[&](U8* b, int threads, int* idx) -> int
    {
        const int n=more? int(fread(b, 1, size_t(bsize), in)): 0;
        if (n<=0)
        {
            more=false;
            return 0;
        }

        crc.Update(b, n);

        // The filter runs before the model and is undone after decoding, so
        // the CRC and the block lengths always describe the original bytes.
        if (use_x86)
            x86_state=bcmext::X86Convert(b, size_t(n), uint32_t(block_off), x86_state, true);
        block_off+=n;

        if (!ptr)
            ptr=MemAlloc<int>(size_t(bsize));
        *idx=Bwt(b, ptr, n, threads);
        if (*idx<1)
            bwt_err=1;

        more=MoreInput();
        if (!more)
        {
            free(ptr);
            ptr=NULL;
        }
        return n;
    };

    int cur=0;
    int idx=0;
    int n=prepare(buf[0], g_threads, &idx);

    cm=new M;
    cm->io=io;
    S64 coded=0; // bytes the model has coded, for the progress

    while (n>0 && !bwt_err)
    {
        int idx2=0;
        int n2=0;

        cm->Put32(U32(n)); // Block size
        cm->Put32(U32(idx)); // BWT index

        if (g_threads>1 && more)
        {
            if (!buf[1])
                buf[1]=MemAlloc<U8>(size_t(bsize));
            const U8* const b=buf[cur];
#if defined(_OPENMP)
            #pragma omp parallel sections num_threads(2)
#endif
            {
#if defined(_OPENMP)
                #pragma omp section
#endif
                for (int i=0; i<n; ++i)
                {
                    cm->Put(b[i]);
                    if (!(i&0xFFFF))
                        Progress(coded+i);
                }
#if defined(_OPENMP)
                #pragma omp section
#endif
                n2=prepare(buf[cur^1], g_threads-1, &idx2);
            }
            cur^=1;
        }
        else
        {
            const U8* const b=buf[cur];
            for (int i=0; i<n; ++i)
            {
                cm->Put(b[i]);
                if (!(i&0xFFFF))
                    Progress(coded+i);
            }
            n2=prepare(buf[cur], g_threads, &idx2);
        }

        coded+=n;
        Progress(coded);
        io->CheckOut();
        CheckCancel();
        n=n2;
        idx=idx2;
    }

    if (bwt_err)
        throw BcmError("libsais_bwt() failed", 3);

    if (ferror(in))
        Fail("Read error");

    cm->Put32(0); // EOF
    cm->Put32(crc()); // CRC32

    cm->Flush();
    io->CheckOut();
    g_in_size=block_off;
}

// max_block: the largest block the stream may hold. A BCM2 header states the
// block size the encoder used, and no block is longer than that.
template<class M>
static void Decompress(uint32_t filter, int max_block)
{
    const bool use_x86 = (filter & BCM2_FLAG_X86) != 0;
    uint32_t x86_state = 0;
    size_t block_off = 0;

    int bsize=0;
    U8* buf[2]={NULL, NULL};
    U8* cmpbuf=NULL; // the original's bytes, when verifying against it
    int freq[2][256];
    int* ptr=NULL;
    // set by finish(): 1 corrupt stream, 2 write error, 3 differs from the
    // original (verifying), 4 more output than --max-output allows
    int err=0;
    int werr=0;
    S64 written=0;

    M* cm=NULL;
    ByteIO* io=NULL;
    struct Release
    {
        U8** b; U8** c; int** p; M** m; ByteIO** io;
        ~Release() { free(b[0]); free(b[1]); free(*c); free(*p); delete *m; delete *io; }
    } release={buf, &cmpbuf, &ptr, &cm, &io};
    (void)release;

    io=new ByteIO;
    io->read=ReadIn;
    cm=new M;
    cm->io=io;
    cm->Init();

    // A block's header: its length (0 at the end of the stream) and its BWT
    // index. Exits on values no encoder writes.
    auto header=[&](int* idx) -> int
    {
        const int n=int(cm->Get32());
        io->CheckIn();
        if (n<=0)
            return 0;
        if (!bsize)
        {
            // The first block sets the block size for the whole stream. Refuse
            // a length that asks for more memory than the encoder can have
            // used.
            if (n>max_block)
                Fail("Corrupt input: block size %d is out of range", n);
            // --max-memory: checked here, where a BCM! stream first states
            // its block size, before any block buffer is reserved.
            const S64 need=S64(n)*5+(g_threads>1? S64(n): 0)+g_model_memory;
            if (g_max_memory>=0 && need>g_max_memory)
                Fail("needs about %.1f MB of memory to decode (%d-byte blocks), more than"
                     " --max-memory", double(need)/1e6, n);
            bsize=n;
        }

        *idx=int(cm->Get32());
        if (n>bsize || *idx<1 || *idx>n)
            Fail("Corrupt input");
        return n;
    };

    // The model decodes a block into slot s, counting its bytes. It touches
    // only the model and `in`.
    // Buffers are allocated by the caller, never here: this may run on a
    // worker thread, which must not throw.
    auto body=[&](int s, int n)
    {
        U8* const b=buf[s];
        int* const f=freq[s];
        memset(f, 0, sizeof(freq[0]));
        for (int i=0; i<n && !io->in_bad; ++i)
        {
            ++f[b[i]=U8(cm->Get())];
            if (!(i&0xFFFF))
                Progress(io->iread);
        }
    };

    // Inverse BW-transform of slot s, in place, then the filter, the CRC and
    // the output. It touches only `out`, the CRC, the filter state and the
    // array, so it can run while the model decodes the next block.
    //
    // Any n bytes with an index in 1..n make libsais follow a permutation of
    // 0..n, so a damaged stream cannot make it read or write outside the
    // arrays: it decodes to wrong bytes, which the CRC rejects. (bcm 1.65
    // walked its own array without a check and read ptr[-1].)
    auto finish=[&](int s, int n, int idx, int threads)
    {
        U8* const b=buf[s];
        if (Unbwt(b, ptr, n, freq[s], idx, threads)!=0)
        {
            err=1;
            return;
        }

        if (use_x86)
            x86_state=bcmext::X86Convert(b, size_t(n), uint32_t(block_off), x86_state, false);
        block_off+=size_t(n);

        crc.Update(b, n);
        written+=n;

        if (g_max_output>=0 && written>g_max_output)
            err=4;
        else if (g_cmp)
        {
            if (fread(cmpbuf, 1, size_t(n), g_cmp)!=size_t(n) || memcmp(cmpbuf, b, size_t(n)))
                err=3;
        }
        else if (!g_test && fwrite(b, 1, size_t(n), out)!=size_t(n))
        {
            err=2;
            werr=errno;
        }
    };

    // Everything a block needs, before any of it runs on a worker thread.
    auto reserve=[&](int s)
    {
        if (!buf[s])
            buf[s]=MemAlloc<U8>(size_t(bsize));
        if (!ptr)
            ptr=MemAlloc<int>(size_t(bsize)+1); // libsais needs n+1
        if (g_cmp && !cmpbuf)
            cmpbuf=MemAlloc<U8>(size_t(bsize));
    };

    int cur=0;
    int idx=0;
    int n=header(&idx);
    if (n>0)
    {
        reserve(cur);
        body(cur, n);
    }

    U32 stored_crc=0;
    bool have_crc=false;

    while (n>0)
    {
        // The next header is read before this block is inverted, so the last
        // block is never overlapped and needs no second buffer.
        int idx2=0;
        const int n2=header(&idx2);
        if (n2==0)
        {
            // The stream is fully decoded: the model goes before the last
            // inverse BWT allocates its array, so a model that frees its
            // tables in its destructor never coexists with that array.
            stored_crc=cm->Get32();
            have_crc=true;
            io->CheckIn();
            delete cm;
            cm=NULL;
        }

        reserve(cur);
        if (g_threads>1 && n2>0)
        {
            const int nxt=cur^1;
            reserve(nxt);
#if defined(_OPENMP)
            #pragma omp parallel sections num_threads(2)
#endif
            {
#if defined(_OPENMP)
                #pragma omp section
#endif
                body(nxt, n2);
#if defined(_OPENMP)
                #pragma omp section
#endif
                finish(cur, n, idx, g_threads-1);
            }
            cur=nxt;
        }
        else
        {
            finish(cur, n, idx, g_threads);
            if (!err && n2>0)
                body(cur, n2);
        }

        io->CheckIn();
        if (err==2)
            Fail("Write error: %s", strerror(werr? werr: EIO));
        if (err==3)
            throw BcmError("the decoded stream differs from the original", 3);
        if (err==4)
            Fail("Output larger than --max-output (%lld bytes)", (long long)g_max_output);
        if (err)
            Fail("Corrupt input");

        n=n2;
        idx=idx2;
        Progress(io->iread);
        CheckCancel();
    }

    if (!have_crc)
    {
        stored_crc=cm->Get32(); // an empty stream
        io->CheckIn();
    }
    if (stored_crc!=crc())
    {
        if (g_cmp)
            throw BcmError("the CRC of the decoded stream does not match", 3);
        Fail("CRC error: the stream is damaged");
    }
    if (g_cmp && getc(g_cmp)!=EOF)
        throw BcmError("the decoded stream is shorter than the original", 3);
    g_out_size=written;
}

#include "cli.h"
