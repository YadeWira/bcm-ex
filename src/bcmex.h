/*

bcmex.h - the bcm-ex codec as a library: one block in memory.

Copyright (C) 2008-2021 Ilya Muravyov (BCM 1.65), changes Copyright (C) 2026
Yade Wira Bravo. Licensed under the Apache License, Version 2.0.

What it does
------------
bcmex_compress() turns n bytes into a "raw block": a 2-byte header and the
arithmetic-coded block (doc/STREAM.md describes every bit of it).
bcmex_decompress() turns a raw block back into the bytes. A raw block is not
a .bcm file: it has no magic, no CRC and holds exactly one block. Whoever
stores it keeps the length and a checksum of the data; a damaged block is
rejected when its structure is wrong, but one that still decodes may give
wrong bytes.

The models write the same bytes on every platform and with or without SIMD:
-m0, -m1 and -m2 here give the same coded block as the bcm command line does
for a one-block file (only the container around it differs).

Threads and errors
------------------
- Reentrant: no global state. Any number of calls may run at once on
  different threads; each call uses one thread and does not need OpenMP.
- Nothing is printed and nothing exits. Errors are return values; the library
  catches its own exceptions (C++ inside), including out of memory, which
  bcmex_decompress() reports apart from a damaged block (BCMEX_NO_MEMORY).

Memory
------
A call allocates and frees everything it uses: compressing n bytes takes
about 5*n (the copy and the suffix array), then n plus the model's tables;
decompressing takes the model's tables, then 4*n for the inverse BWT.
bcmex_memory() gives the peak. The tables are about 1 MB for model 0, 72 MB
for model 1 and 190 MB for model 2.

Building
--------
Compile src/bcmex.cpp (C++11) with src/ and third_party/libsais on the
include path, and link third_party/libsais/libsais.c (no OpenMP needed). The
headers it uses are src/codec.h, platform.h, x86f.h, cm1.h, cm2.h and
cm1_tables.h; nothing else of bcm-ex. `make lib` builds libbcmex.a.

*/

#ifndef BCMEX_H
#define BCMEX_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The version of this interface and of the raw block format. */
#define BCMEX_API_VERSION 1

/* The largest block, in bytes: the BWT works on up to 2^31-1 bytes, and
   bcm-ex limits blocks to 2047 MB. */
#define BCMEX_MAX_BLOCK ((size_t)2047 << 20)

/* Compresses src[0..n-1] into dst, which has room for cap bytes.
   model: 0 (BCM's original), 1 (mixing, the default of the command line) or
   2 (strong mixing).
   x86: -1 decide from the data, 0 never, 1 always apply the x86 filter.
   Returns the size of the raw block, or 0 if it does not fit in cap, or n is
   above BCMEX_MAX_BLOCK, or an argument is invalid, or memory ran out.
   A block that does not fit stops early: on incompressible data, a cap of
   about n stops the call soon after the output reaches cap.
   n may be 0; the raw block is then 10 bytes.
   An arithmetic coder has no useful worst case: random data grows by 0.3%
   to 0.6% depending on the model, but a crafted input could grow more. Give a cap
   of what is worth storing (n, say) and store the block uncompressed when
   this returns 0. */
size_t bcmex_compress(const void *src, size_t n, void *dst, size_t cap,
                      int model, int x86);

/* What bcmex_decompress() and bcmex_decoded_size() return when memory ran
   out, as opposed to -1 for a damaged block: the same block may decode later,
   or on a machine with more memory. (Defined since bcm-ex 2.3.1; 2.3.0
   returned -1 for both.) */
#define BCMEX_NO_MEMORY (-2)

/* Decompresses the raw block src[0..n-1] into dst, which has room for
   out_cap bytes. Returns the number of bytes written; -1 if the block is
   damaged or needs more than out_cap bytes; BCMEX_NO_MEMORY (-2) if memory
   ran out. Never writes more than out_cap bytes; after an error the contents
   of dst are undefined. */
long long bcmex_decompress(const void *src, size_t n, void *dst, size_t out_cap);

/* The size of the data a raw block decodes to, read from its first bytes
   (it decodes the length, nothing more), or -1 if the block is damaged
   (BCMEX_NO_MEMORY if its 128 KB of buffers could not be allocated). Lets
   the caller size dst before bcmex_decompress(). */
long long bcmex_decoded_size(const void *src, size_t n);

/* The most memory, in bytes, that a call on a block of n bytes allocates. */
size_t bcmex_memory(int model, size_t n);

#ifdef __cplusplus
}
#endif

#endif /* BCMEX_H */
