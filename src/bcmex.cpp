/*

bcmex.cpp - the bcm-ex codec as a library (see bcmex.h and doc/STREAM.md).

Copyright (C) 2008-2021 Ilya Muravyov (BCM 1.65), changes Copyright (C) 2026
Yade Wira Bravo. Licensed under the Apache License, Version 2.0.

*/

#include "codec.h"
#include "bcmex.h"

#include <new>

namespace
{

// A raw block: method, flags, then the coded block (doc/STREAM.md).
enum { kHeader=2, kFlagX86=1 };

// The model's tables, as the command line counts them (cli.h, DecodeMemory).
size_t ModelMemory(int model)
{
    return model==2? size_t(190)<<20: model==1? size_t(72)<<20: size_t(1)<<20;
}

// The sink writes into the caller's buffer and remembers that it overflowed;
// the source reads the caller's buffer once.
struct MemSink
{
    U8* dst;
    size_t cap;
    size_t pos;
};

int SinkWrite(void* ctx, const U8* p, size_t n)
{
    MemSink* s=static_cast<MemSink*>(ctx);
    if (n>s->cap-s->pos)
        return ENOSPC;
    memcpy(s->dst+s->pos, p, n);
    s->pos+=n;
    return 0;
}

struct MemSource
{
    const U8* src;
    size_t n;
    size_t pos;
};

size_t SourceRead(void* ctx, U8* p, size_t cap, int*)
{
    MemSource* s=static_cast<MemSource*>(ctx);
    const size_t k=s->n-s->pos<cap? s->n-s->pos: cap;
    memcpy(p, s->src+s->pos, k);
    s->pos+=k;
    return k;
}

// Everything one call holds, freed whatever happens.
struct Buffers
{
    U8* buf;
    int* sa;
    ByteIO* io;
    Encoder* model;
    void (*drop)(Encoder*);
    Buffers(): buf(NULL), sa(NULL), io(NULL), model(NULL), drop(NULL) {}
    ~Buffers()
    {
        free(buf);
        free(sa);
        if (model)
            drop(model);
        delete io;
    }
};

template<class M>
void Drop(Encoder* e)
{
    delete static_cast<M*>(e);
}

template<class M>
M* NewModel(Buffers& b)
{
    M* m=new M;
    b.model=m;
    b.drop=Drop<M>;
    m->io=b.io;
    return m;
}

// Codes the transformed block. Stops early once the output no longer fits:
// the sink has refused a chunk.
template<class M>
void CodeBlock(Buffers& b, int n, int idx)
{
    M* m=NewModel<M>(b);
    m->Put32(U32(n));
    if (n>0)
    {
        m->Put32(U32(idx));
        const U8* const p=b.buf;
        for (int i=0; i<n; ++i)
        {
            m->Put(p[i]);
            if (!(i&0xFFFF) && b.io->out_bad)
                return;
        }
    }
    m->Flush();
}

// Decodes the block into out (room for at least n bytes). Returns false on a
// damaged stream.
template<class M>
bool DecodeBlock(Buffers& b, U8* out, size_t out_cap, int* n_out, int* idx_out, int freq[256])
{
    M* m=NewModel<M>(b);
    m->Init();
    const U32 n=m->Get32();
    if (b.io->in_bad)
        return false;
    *n_out=0;
    if (n==0)
        return true;
    if (n>BCMEX_MAX_BLOCK || n>out_cap)
        return false;
    const U32 idx=m->Get32();
    if (idx<1 || idx>n)
        return false;
    memset(freq, 0, 256*sizeof(int));
    for (U32 i=0; i<n; ++i)
    {
        ++freq[out[i]=U8(m->Get())];
        if (!(i&0xFFFF) && b.io->in_bad)
            return false;
    }
    if (b.io->in_bad)
        return false;
    *n_out=int(n);
    *idx_out=int(idx);
    return true;
}

} // namespace

extern "C" size_t bcmex_compress(const void* src, size_t n, void* dst, size_t cap,
                                 int model, int x86)
{
    if (model<0 || model>2 || x86<-1 || x86>1 || n>BCMEX_MAX_BLOCK || (n && !src) ||
        !dst || cap<kHeader)
        return 0;
    try
    {
        Buffers b;
        const int len=int(n);
        b.buf=MemAlloc<U8>(n);
        if (n)
            memcpy(b.buf, src, n);

        const bool use_x86= x86==1 || (x86==-1 && LooksLikeX86(b.buf, len));
        if (use_x86)
            bcmext::X86Convert(b.buf, n, 0, 0, true);

        int idx=0;
        if (len>0)
        {
            b.sa=MemAlloc<int>(n);
            idx=Bwt(b.buf, b.sa, len, 1);
            free(b.sa);
            b.sa=NULL;
            if (idx<1)
                return 0;
        }

        U8* const d=static_cast<U8*>(dst);
        d[0]=U8(model);
        d[1]=U8(use_x86? kFlagX86: 0);
        MemSink sink={d+kHeader, cap-kHeader, 0};
        b.io=new ByteIO;
        b.io->write=SinkWrite;
        b.io->wctx=&sink;

        if (model==2)
            CodeBlock<CM2>(b, len, idx);
        else if (model==1)
            CodeBlock<CM1>(b, len, idx);
        else
            CodeBlock<CM>(b, len, idx);
        if (b.io->out_bad)
            return 0;
        return kHeader+sink.pos;
    }
    catch (...)
    {
        return 0;
    }
}

extern "C" long long bcmex_decompress(const void* src, size_t n, void* dst, size_t out_cap)
{
    if (!src || n<kHeader || (out_cap && !dst))
        return -1;
    const U8* const s=static_cast<const U8*>(src);
    const int model=s[0];
    const int flags=s[1];
    if (model>2 || (flags&~kFlagX86))
        return -1;
    try
    {
        Buffers b;
        MemSource source={s+kHeader, n-kHeader, 0};
        b.io=new ByteIO;
        b.io->read=SourceRead;
        b.io->rctx=&source;

        // The inverse BWT works in place in dst.
        U8* const out=static_cast<U8*>(dst);
        int len=0;
        int idx=0;
        int freq[256];
        bool ok;
        if (model==2)
            ok=DecodeBlock<CM2>(b, out, out_cap, &len, &idx, freq);
        else if (model==1)
            ok=DecodeBlock<CM1>(b, out, out_cap, &len, &idx, freq);
        else
            ok=DecodeBlock<CM>(b, out, out_cap, &len, &idx, freq);
        if (!ok)
            return -1;
        if (len==0)
            return 0;

        // The model goes before the suffix array comes.
        b.drop(b.model);
        b.model=NULL;
        b.sa=MemAlloc<int>(size_t(len)+1);
        const int r=Unbwt(out, b.sa, len, freq, idx, 1);
        if (r!=0)
            return r==-2? BCMEX_NO_MEMORY: -1; // libsais: -2 is a failed allocation
        if (flags&kFlagX86)
            bcmext::X86Convert(out, size_t(len), 0, 0, false);
        return len;
    }
    catch (BcmNoMemory&)
    {
        return BCMEX_NO_MEMORY;
    }
    catch (std::bad_alloc&)
    {
        return BCMEX_NO_MEMORY;
    }
    catch (...)
    {
        return -1;
    }
}

extern "C" long long bcmex_decoded_size(const void* src, size_t n)
{
    if (!src || n<kHeader)
        return -1;
    const U8* const s=static_cast<const U8*>(src);
    if (s[0]>2 || (s[1]&~kFlagX86))
        return -1;
    try
    {
        // The length is coded at p=1/2, so it needs the coder but no model.
        MemSource source={s+kHeader, n-kHeader, 0};
        ByteIO* io=new ByteIO;
        io->read=SourceRead;
        io->rctx=&source;
        Encoder e;
        e.io=io;
        e.Init();
        U32 len=0;
        for (int i=0; i<32; ++i)
            len+=len+U32(e.DecodeBit<1>(1));
        const bool bad=io->in_bad!=0;
        delete io;
        if (bad || len>BCMEX_MAX_BLOCK)
            return -1;
        return len;
    }
    catch (std::bad_alloc&)
    {
        return BCMEX_NO_MEMORY;
    }
    catch (...)
    {
        return -1;
    }
}

extern "C" size_t bcmex_memory(int model, size_t n)
{
    if (model<0 || model>2)
        model=2;
    // Compressing: the copy and the suffix array (5n), then the block and the
    // model. Decompressing: the block (the caller's) and the model, then the
    // suffix array (4n+4). Plus the coder's two 64 KB buffers.
    const size_t bwt=n*5+4;
    const size_t cm=n+ModelMemory(model);
    return (bwt>cm? bwt: cm)+(size_t(1)<<17);
}
