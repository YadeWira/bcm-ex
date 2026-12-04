# bcm-ex stream format

This is the byte-exact description of what bcm-ex writes: the raw block of
the library (`src/bcmex.h`), the `BCM2` file of bcm-ex 2.x and the `BCM!`
file of BCM 1.x. It is meant to be enough to write a decoder from scratch.

The source is the reference: where this text and the code disagree, the code
is right and this text is a bug. Models 1 and 2 are only outlined here (§8);
their exact definition is `src/cm1.h` and `src/cm2.h`.

All arithmetic is on unsigned 32-bit integers (`U32`) unless stated, with
wrap-around; `>>` on a signed value is an arithmetic shift.

## 1. The layers

Compressing one block of `n` bytes, `T[0..n-1]`:

1. **x86 filter** (optional, §6): `T` is rewritten in place.
2. **BWT** (§5): `T` becomes `L[0..n-1]` and a primary index `idx`, 1..n.
3. **Model and coder** (§3, §4, §7, §8): the block length, `idx` and the
   bytes of `L` are arithmetic-coded.

Decoding runs the same steps backwards: decode the length, `idx` and `L`,
invert the BWT, undo the filter.

## 2. Containers

### 2.1 Raw block (library, `BCMEX_API_VERSION` 1)

| offset | size | field |
|---|---|---|
| 0 | 1 | method: 0, 1 or 2 (the model, §7 and §8) |
| 1 | 1 | flags: bit 0 set if the x86 filter was applied; the other bits are 0 |
| 2 | ... | the coded block |

The coded block is one coder (§3) and one fresh model, coding in order:

1. `Put32(n)`, the block length (§4). `n` may be 0.
2. If `n > 0`: `Put32(idx)`, then the `n` bytes of `L`, each with the model.
3. `Flush()`: the 4 bytes that end the coder.

There is no magic, no CRC and no second block. The x86 filter starts with
`ip = 0` and `state = 0`. An empty block is 10 bytes.

### 2.2 `BCM2` file (bcm-ex 2.0 and later)

| offset | size | field |
|---|---|---|
| 0 | 4 | `BCM2` (0x42 0x43 0x4D 0x32) |
| 4 | 1 | flags: bit 0 x86 filter, bit 1 LZP (never written; refused) |
| 5 | 1 | method: 0, 1 or 2 |
| 6 | 4 | block size the encoder used, little-endian; no block is longer |
| 10 | ... | the coded stream |

The coded stream is **one** coder and **one** model for the whole file: the
model is not reset between blocks. For each block, in order:

1. `Put32(n)` (n > 0), `Put32(idx)`, then the `n` bytes of `L`.

and at the end:

2. `Put32(0)`, then `Put32(crc)`: the CRC-32 of the whole original input
   (before the filter; the reflected polynomial 0xEDB88320, initial value and
   final XOR 0xFFFFFFFF, as in zlib).
3. `Flush()`.

All blocks have the stated size except the last, which may be shorter. The x86
filter's `ip` is the offset of the block in the file (mod 2^32), and its
`state` is carried from block to block. A file of one block therefore codes
its block exactly as a raw block of the same method does; only the header and
the tail differ.

### 2.3 `BCM!` file (BCM 1.x, read-only in bcm-ex)

Four bytes `BCM!` (0x42 0x43 0x4D 0x21), then the coded stream of §2.2 with
model 0 and no filter. There is no block size in the header; the first block
sets it.

## 3. The arithmetic coder

The coder keeps `low = 0`, `high = 0xFFFFFFFF` and, when decoding, `code`.
A bit is coded with a probability `p` that it is **1**, on a scale of
`2^P_LOG`:

```
EncodeBit(P_LOG, bit, p):
    mid = low + ((U64)(high - low) * p >> P_LOG)       // 64-bit product
    if bit: high = mid
    else:   low = mid + 1
    while ((low ^ high) < 2^24):                        // top bytes equal
        output byte (low >> 24)
        low = low << 8
        high = (high << 8) | 255

Flush():                                                // end of stream
    repeat 4 times:
        output byte (low >> 24)
        low = low << 8
```

Decoding mirrors it:

```
Init():                                                 // before the first bit
    code = the first 4 bytes, most significant first

DecodeBit(P_LOG, p):
    mid = low + ((U64)(high - low) * p >> P_LOG)
    bit = (code <= mid)
    if bit: high = mid
    else:   low = mid + 1
    while ((low ^ high) < 2^24):
        low = low << 8
        high = (high << 8) | 255
        code = (code << 8) | next byte
    return bit
```

Past the end of the input, "next byte" is -1, so `code` becomes
0xFFFFFFFF; a valid stream never depends on those bytes (the decoder may read
a few of them after its last bit). bcm-ex refuses a stream once it has read
1024 bytes past its end.

Model 0 codes with `P_LOG = 18`; models 1 and 2 with `P_LOG = 16`.

## 4. Put32 and Get32

A 32-bit number is coded most significant bit first, each bit with
`P_LOG = 1, p = 1` (one half), the same in every model:

```
Put32(x): for i = 31 down to 0: EncodeBit(1, (x >> i) & 1, 1)
Get32():  x = 0; repeat 32 times: x = 2*x + DecodeBit(1, 1); return x
```

Because these bits do not touch the model, the length of a block can be read
with the coder alone (that is what `bcmex_decoded_size()` does).

Limits a decoder should check, as bcm-ex does: `1 <= idx <= n`; `n` no larger
than the stated block size (`BCM2`), than the output room (raw block), and
than 2047 MB.

## 5. The BWT

For `T[0..n-1]`, take the `n + 1` suffixes `T[i..n-1]` for `i = 0..n`
(the last one is empty) and sort them; the empty suffix sorts first. For the
suffix at sorted position `r`, starting at `i`:

- if `i > 0`, the next byte of `L` is `T[i-1]`;
- if `i = 0`, nothing is output and `idx = r`.

So `L` has `n` bytes and `idx` is 1..n. Examples: `banana` gives
`L = annbaa`, `idx = 4`; `abracadabra` gives `L = ardrcaaaabb`, `idx = 3`.
This is what `libsais_bwt()` computes; `libsais_unbwt()` inverts it.

Inverting: count the bytes of `L` (`C[c]`, the number of bytes smaller than
`c`), map each position to the next with the usual LF mapping, skipping the
position of the empty suffix at `idx`; or call `libsais_unbwt(L, T, A, n,
freq, idx)` with `freq` the byte counts of `L`. A damaged `L` with a valid
`idx` still inverts to `n` bytes, only wrong ones.

## 6. The x86 filter

The x86 BCJ filter of the LZMA SDK (`x86_Convert`): it turns the relative
targets of E8 (call) and E9 (jmp) instructions into absolute ones, which
repeat more. Encoding and decoding differ only in `+` and `-`:

```
X86Convert(data, size, ip, state, encoding) -> new state:
    pos = 0
    mask = state & 7
    if size < 5: return 0
    size = size - 4
    ip = ip + 5
    loop:
        p = first position >= pos, < size, with (data[p] & 0xFE) == 0xE8
        d = p - pos;  pos = p
        if no such position:
            return (d > 2) ? 0 : mask >> d        // with p = size for d
        if d > 2:
            mask = 0
        else:
            mask = mask >> d
            if mask != 0 and (mask > 4 or mask == 3 or IsConvertible(data[p + (mask >> 1) + 1])):
                mask = (mask >> 1) | 4
                pos = pos + 1
                continue
        if IsConvertible(data[p + 4]):
            v = data[p+1] | data[p+2] << 8 | data[p+3] << 16 | data[p+4] << 24
            cur = ip + pos
            pos = pos + 5
            v = encoding ? v + cur : v - cur
            if mask != 0:
                sh = (mask & 6) << 2
                if IsConvertible((v >> sh) & 255):
                    v = v ^ ((0x100 << sh) - 1)
                    v = encoding ? v + cur : v - cur
                mask = 0
            data[p+1] = v;  data[p+2] = v >> 8;  data[p+3] = v >> 16
            data[p+4] = 0 - ((v >> 24) & 1)
        else:
            mask = (mask >> 1) | 4
            pos = pos + 1

IsConvertible(b) = (b == 0x00 or b == 0xFF)
```

(When no E8/E9 is found, `d` is `size - pos`.) The code is `src/x86f.h`.

Whether to apply it is the encoder's choice and is recorded in the flags. The
command line and `x86 = -1` decide from the first block: on if it starts with
an MZ, ELF or Mach-O header, or if the filter would change more than 1% of
its bytes.

## 7. Model 0 (BCM 1.65's model)

State, all 16-bit probabilities of a 1 (65536 = certain):

```
counter0[256]          rate 2, start 32768
counter1[256][256]     rate 4, start 32768
counter2[2][256][17]   rate 6, start counter2[f][ctx][k] = k*4096 - (k == 16)
c1 = 0, c2 = 0         the previous two bytes
run = 0                how many times in a row c1 == c2
```

A counter of rate `R` updates as:

```
bit 1: p = p + ((p ^ 0xFFFF) >> R)
bit 0: p = p - (p >> R)
```

Each byte `c` is coded bit by bit, most significant first, with a context
`ctx` that starts at 1 and becomes `2*ctx + bit` after each bit:

```
f = (run > 2) ? 1 : 0
ctx = 1
for each bit b of c, from bit 7 to bit 0:
    p0 = counter0[ctx]
    p1 = counter1[c1][ctx]
    p2 = counter1[c2][ctx]
    p  = (((p0 + p1) * 7) + p2 + p2) >> 4               // 0..65535
    j  = p >> 12                                        // 0..15
    x1 = counter2[f][ctx][j]
    x2 = counter2[f][ctx][j + 1]
    ssep = x1 + (((x2 - x1) * (p & 4095)) >> 12)        // signed arithmetic
    code b with P_LOG = 18 and probability p + 3*ssep
    update counter0[ctx], counter1[c1][ctx], counter2[f][ctx][j] and
           counter2[f][ctx][j + 1] with b
    ctx = 2*ctx + b
c2 = c1
c1 = c                                                  // ctx - 256
run = (c1 == c2) ? run + 1 : 0
```

Note that `counter1[c2][ctx]` is read but only `counter1[c1][ctx]` is
updated, and that `x2 - x1` may be negative: the product and the shift are
on signed integers. The code is `struct CM` in `src/codec.h`.

## 8. Models 1 and 2 (bcm-ex 2.1)

Both code each byte in two steps:

1. **A flag**: is this byte equal to the previous one? In BWT output it is
   about two times in three, and then nothing else is coded for the byte.
   The flag is predicted by mixing counters for the run length, the previous
   bytes, the flag history and the length of the last run, plus three
   estimates of how likely the previous byte is under the byte model.
2. **Otherwise the byte**, bit by bit, knowing it differs from the previous
   one. The contexts are taken over the run-collapsed history (the previous
   byte, the byte before its run, and so on). Model 1 mixes orders 0, 1,
   sparse 1, 2 and a hashed order 3 with a run model, in two mixers and two
   adaptive probability maps; model 2 adds bit-history states, hashed order 4,
   two sparse order-2 contexts and two match models, in four mixers.

Every step is integer arithmetic and table lookups, with one fixed table
(`CM1_SQUASH` in `src/cm1_tables.h`, the logistic function in 1/128 steps);
nothing depends on the platform's floating point. The SSE2 code computes
exactly what the plain C++ next to it computes, and that plain C++ path (the
`#else` branches, also used with `-DCM1_NO_SIMD`) is the definition: a decoder
reproduces it.

Memory: about 58 MB of tables for model 1 and 182 MB for model 2, plus the
block.

## 9. Checking a decoder

- `bcm selftest` and `tests/api-test.cpp` pin the CRC-32 of coded streams for
  fixed samples, per model; a decoder that decodes them back is right.
- A one-block `BCM2` file and the raw block of the same data, method and
  filter setting hold the same coded bytes except the raw block's last 4
  (its `Flush()`; the file goes on with `Put32(0)` and the CRC). For example
  `bcm a -x- -m1 -b1 file` against `bcmex_compress(data, n, dst, cap, 1, 0)`.
