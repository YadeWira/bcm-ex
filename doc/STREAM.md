# bcm-ex stream format

This is the byte-exact description of what bcm-ex writes: the raw block of
the library (`src/bcmex.h`), the `BCM2` file of bcm-ex 2.x and the `BCM!`
file of BCM 1.x. It is meant to be enough to write a decoder from scratch.

The source is the reference: where this text and the code disagree, the code
is right and this text is a bug.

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
position of the empty suffix at `idx` (as if a sentinel row were inserted there); or call `libsais_unbwt(L, T, A, n,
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
Unlike the SDK's `x86_Convert`, which returns the bytes it processed, this
returns the new state, 0 for a block under 5 bytes; such a block can only be
the last one, so its state is never used.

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

Both models code each byte in two steps:

1. **A flag** `y`: is this byte equal to the previous one (`b1`)? If so,
   nothing else is coded for the byte.
2. **Otherwise the byte**, bit by bit, most significant first, knowing it
   differs from `b1`.

Every probability is coded with `P_LOG = 16` (§3) and is 1..65535. Model 2 is
model 1 with more inputs and two more mixers (§8.4); §8.1 to §8.3 define model
1 and the parts both share. The code is `struct CM1` in `src/cm1.h` and
`struct CM2` in `src/cm2.h`; the plain C++ (the `#else` branches, also used
with `-DCM1_NO_SIMD`) is what this section transcribes, and the SSE2 code
computes the same numbers.

### 8.1 Building blocks

**Squash.** `SQ[0..4095]` is the table `CM1_SQUASH` of `src/cm1_tables.h`:

```
SQ[d + 2048] = round(65536 / (1 + exp(-d / 128))), clamped to 1..65535,  d = -2048..2047
```

Copy the table rather than computing it (it is what the stream depends on);
computing it in double precision with `floor(x + 0.5)` gives the same 4096
values. Checks: `SQ[0] = 1`, `SQ[1024] = 22`, `SQ[2048] = 32768`,
`SQ[4095] = 65535`, and the CRC-32 of the table as 4096 little-endian 16-bit
values is `0x8d695f06`.

**Stretch.** Two tables of 4096 signed values, built once:

```
for p = 8, 24, 40, ..., 65528 (p = 16*i + 8), with j starting at 0 and kept:
    while j < 4095 and SQ[j] < p: j = j + 1
    d = j
    if j > 0 and p - SQ[j-1] < SQ[j] - p: d = j - 1
    st[i] = d - 2048                                 // i = p >> 4
sst[i] = st[SQ[i] >> 4]          for i = 0..4095    // from st before the clamp
st4[i] = clamp(st[i], -800, 800) for i = 0..4095
```

`S(p) = st4[p >> 4]` is the stretch of a 16-bit probability, used for every
input.

**Fixed-rate counter** of rate `R`: a 16-bit probability of a 1, updated as in
model 0 (§7): bit 1: `p += (p ^ 0xFFFF) >> R`; bit 0: `p -= p >> R`. All start
at 32768 unless stated.

**Adaptive counter**: a 16-bit `p` (start 32768) and a count `n` (start 0).
With the table `r[i] = max(131072 / (2i + 3), 1024)` for `i = 0..127` (integer
division):

```
Update(y):  q = p;  rt = r[n]
            p = y ? q + (((65535 - q) * rt) >> 16) : q - ((q * rt) >> 16)
            if n < 127: n = n + 1
```

(The source calls it `ACounter`, with `AdaptiveRate<6>`; there are two
identical rate tables, `rate_run` and `rate_map`.)

**Bit history**: one byte `h` = `n0 | n1 << 3 | l << 6`: the counts of zeros
and ones (0..7) and the last two bits. Start 0. After bit `y`:

```
y = 1: n1 = min(n1 + 1, 7); if n0 > 1: n0 = n0 / 2 + 1
y = 0: n0 = min(n0 + 1, 7); if n1 > 1: n1 = n1 / 2 + 1
l = ((l << 1) | y) & 3
```

**Mixer**: a weight set is a vector of signed 16-bit weights, one per input
slot (16 slots in model 1's byte model, 8 in its flag model). Inputs `x[k]`
are signed 16-bit (within ±800, or 256). With weight set `w`:

```
Dot(w)      = clamp((sum over k of x[k] * w[k]) >> 15, -2047, 2047) + 2048    // 32-bit sum; 1..4095
Train(w, e):  for each k: w[k] = clamp(w[k] + ((x[k] * e + 16384) >> 15), -32768, 32767)
```

A weight set initialised "with `a` inputs" has `w[k] = 32768 / a` (integer
division: 10922 for 3, 4681 for 7) for `k < a` and 0 for the other slots.
The byte mixers are initialised with 3 inputs although they have 11 or 20:
that is deliberate, and the stream depends on it.
Slots whose input is always 0 never change, so a decoder may leave them out.

**APM** (adaptive probability map): a context selects 33 16-bit entries,
initialised to `clamp(SQ[clamp(128j - 2048, -2047, 2047) + 2048], 16, 65520)`
for `j = 0..32`. Given the final stretch (below), with `t` the 33 entries:

```
pa = (t[lo] * (128 - wt) + t[lo + 1] * wt) >> 7
after coding y:  e = t[lo + (wt >> 6)]                  // the nearer entry
                 g = y ? 65662 : 0                      // (y << 16) + (y << 7) - 2y
                 e = e + ((g - e) >> 7)                 // signed, arithmetic shift
```

**The final probability** from two mixer outputs `i1 = Dot(wa)` and
`i2 = Dot(wb)`, and two APMs `ta`, `tb`:

```
p1 = SQ[i1];  p2 = SQ[i2]
i3 = ((sst[i1] + sst[i2]) >> 1) + 2048;  p3 = SQ[i3]
sm = sst[i3] + 2048;  lo = sm >> 7;  wt = sm & 127      // lo 0..31
pa, pb from ta, tb with lo and wt (as above)
p = (p3*2 + pa*3 + pb*3) >> 3   in the flag model
p = (p3*4 + pa*6 + pb*6) >> 4   in the byte model
if p == 0: p = 1
code the bit y with P_LOG = 16 and p
Train(wa, ((y << 12) - (p1 >> 4)) * 3);  Train(wb, ((y << 12) - (p2 >> 4)) * 3)
update the nearer entry of ta and of tb
```

**Path product** (an estimate of how likely a whole byte `b` is, from a
256-node tree of probabilities `q[1..255]` indexed like `ctx` in §7):

```
PathP(P, q, bit) = (P * (bit ? q : 65536 - q)) >> 16    // U32; P starts at 65536
```

The product fits in 32 bits because a fixed-rate counter stays within
1..65535 (it never reaches 0). APM entries also stay within 0..65535, so
16-bit storage is enough everywhere.

**Run bucket**: `RunBucket(x)` is `x` for `x < 12`, then 12 for 12..15, 13
for 16..31, 14 for 32..63 and 15 for 64 or more.

### 8.2 Model 1: state

All 16-bit probabilities start at 32768, bit histories and bytes at 0.

| name | size | what |
|---|---|---|
| `c0[256]` | | order 0, the fast counter (rate 2) |
| `c0s[256]` | | order 0, slow (rate 5) |
| `hs0[256]` | bytes | order 0 bit histories |
| `h0[256]` | 16-bit | the last bits seen at each node, after a leading 1; **start 1** |
| `c1, c2, c3, c4` | `[256][256]` each | `[byte][ctx]`: order 1, and sparse contexts |
| `o2` | `[65536][272]` | order 2: a row per two bytes, see below |
| `o3` | `[2^19][16]` | hashed order 3 |
| `map_h0` | `[8192][8]` adaptive | `h0` state → probability |
| `map_s` | `[256][8]` adaptive | `hs0` state → probability |
| `run_model` | `[16][4]` adaptive | the run model |
| `w1` | `[8][32]` weight sets, 16 slots, 3 inputs | byte mixer 1 |
| `w2` | `[2][16][16]` weight sets, 16 slots, 3 inputs | byte mixer 2 |
| `a1` | `[2][256]` APM | byte APM 1 |
| `a2` | `[256][256]` APM | byte APM 2 |
| `fc` | `[4][65536]` | flag counters |
| `fr1` | `[8192]` | flag counter by run lengths |
| `fw1` | `[32]` weight sets, 8 slots, 7 inputs | flag mixer 1 |
| `fw2` | `[256]` weight sets, 8 slots, 7 inputs | flag mixer 2 |
| `fa`, `fb` | `[1024]` APM each | flag APMs |
| `eh` | 8 bits | the last 8 flags |
| `b1, b2, b3, b4` | | the last four bytes, `b1` the latest |
| `run` | 0..65535 | how many flags of 1 in a row before this byte |
| `hd` | 64 bits | the last 8 bytes that differ from the byte before them |
| `d2` | | the byte before `b1`'s run |
| `lrun[256]` | | for each byte value, the length of its last run |

An order-2 row has 272 counters: entries 1..15 are the tree of the first
nibble (indexed by `nx`, 1..15), and then 16 blocks of 16, one per first
nibble, for the tree of the second (block `v` starts at `16 + 16v`, entries
1..15 of it used). An `o3` slot is 16 counters, the tree of one nibble.
Index 0 of every tree is never used. The `h0` table is indexed by values
below 8192, so `map_h0[h0[ctx]][bit]` is in range.

### 8.3 Model 1: coding a byte

```
Code(c):                                   // c is the byte; decoding returns it
    y = Flag(c)
    if y == 1:
        for i = 7 down to 0, with n starting at 1:        // c0 learns b1's path
            bb = (b1 >> i) & 1;  update c0[n] with bb at rate 2;  n = 2n + bb
        if run < 65535: run = run + 1
        EndByte(b1)
        return b1
    nb = Byte(c)                            // the 8 bits; nb != b1
    lrun[b1] = run
    run = 0
    EndByte(nb)
    return nb

EndByte(c):
    if c != b1:
        d2 = b1
        hd = (hd << 8) | c
    b4 = b3;  b3 = b2;  b2 = b1;  b1 = c
```

So `hd & 255` is always `b1`, and `d2 = (hd >> 8) & 255`; below,
`d3 = (hd >> 16) & 255` and `d4 = (hd >> 24) & 255`. The byte step reads
`run` before `Code` resets it to 0.

**The flag.**

```
Flag(c):
    rr = min(run, 31);  h8 = eh & 255;  q1 = RunBucket(lrun[b1])
    k1  = fc[0][b1 << 5 | rr]
    k3  = fc[1][(U32)((b1 << 16 | b2 << 8 | b3) * 0x9E3779B1) >> 16]
    k5  = fc[2][b1 << 8 | h8]
    kf  = fc[3][b1 << 8 | b2]
    kr1 = fr1[q1 << 9 | rr << 4 | (eh & 15)]

    // how likely b1 is again, by the byte model's order 0, 1 and 2 counters
    P0 = P1 = P2 = 65536;  n = 1;  m = 1;  B = 0
    R = the o2 row of (b1 << 8 | b2)                    // note: b2 here, not d2
    for i = 7 down to 0:
        if i == 3: B = 16 + 16*(n - 16);  m = 1          // second nibble's block
        bb = (b1 >> i) & 1
        P0 = PathP(P0, c0[n], bb)
        P1 = PathP(P1, c1[b1][n], bb)
        P2 = PathP(P2, R[B + m], bb)
        n = 2n + bb;  m = 2m + bb

    x[0] = S(min(P1, 65535))      x[4] = S(min(P0, 65535))
    x[1] = S(k1)                  x[5] = S(k5)
    x[2] = S(min(P2, 65535))      x[6] = S(kf)
    x[3] = S(k3)                  x[7] = S(kr1)      // its weight starts at 0

    i1 = Dot(fw1[rr]);  i2 = Dot(fw2[b1])
    APMs: ta = fa[rr << 5 | (h8 & 31)],  tb = fb[b1 << 2 | min(rr, 3)]
    code y = (c == b1) with the flag mix of §8.1
    update k1, k3, k5, kr1 with y at rate 4, kf at rate 2
    eh = ((eh << 1) | y) & 255
    return y
```

(bcm-ex keeps `P1` and `P2` while `b1 << 8 | b2` stays the same; nothing
they read changes in between, so computing them every time gives the same
numbers.)

**The byte.** Set up once per byte:

```
rb = min(run, 15)
R1 = c1[b1];  R2 = c2[d2];  R3 = c3[b3];  R4 = c4[d4]        // rows of 256
RO2 = the o2 row of (b1 << 8 | d2);  O2 = its first 16 entries
x3  = b1 << 16 | d2 << 8 | d3
O3  = o3 slot (U32)(x3 * 0x9E3779B1) >> 13                  // 16 counters
A1  = a1[run > 2];  A2 = a2[b1];  RM = run_model[rb]
ctx = 1;  nx = 1;  inrun = true                             // inrun: the bits so far are b1's
```

Then for bit `BT = 0..7` (bit `7 - BT` of the byte):

```
if BT == 7 and inrun:            // the first 7 bits are b1's, so the last is not
    ctx = 2*ctx + ((b1 & 1) ^ 1);  nothing is coded or updated;  stop
if BT == 2:
    Q3 = o3 slots starting at 4 * ((U32)((x3 | (ctx - 3) << 24) * 0x2545F491) >> 15)   // 4 slots of 16
if BT == 4:
    O2 = the block of RO2 starting at 16 + 16*(ctx - 16)
    O3 = slot (ctx & 3) of Q3
    nx = 1

inputs:
    x[0] = S(c0[ctx])           x[6] = run model, below
    x[1] = S(R4[ctx])           x[7] = S(R3[ctx])
    x[2] = S(R2[ctx])           x[8] = S(c0s[ctx])
    x[3] = S(O2[nx])            x[9] = S(map_s[hs0[ctx]][BT].p)
    x[4] = S(O3[nx])            x[10] = S(map_h0[h0[ctx]][BT].p)
    x[5] = S(R1[ctx])           x[11..15] = 0
    run model: if inrun: ex = (b1 >> (7 - BT)) & 1;  v = S(RM[BT >> 1].p);  x[6] = ex ? v : -v
               else x[6] = 0

mixers:  i1 = Dot(w1[BT][(inrun ? 0 : 16) + rb])
         i2 = Dot(w2[inrun ? 1 : 0][b1 >> 4][(ctx >> max(BT - 3, 0)) & 15])
APMs:    ta = A1[ctx],  tb = A2[ctx]
code y (bit 7 - BT of c) with the byte mix of §8.1

updates, after the mixers and APMs:
    c0[ctx], R1[ctx]                                 rate 2
    R2[ctx], R3[ctx], R4[ctx], O2[nx], O3[nx]         rate 4
    c0s[ctx]                                         rate 5
    map_s[hs0[ctx]][BT], map_h0[h0[ctx]][BT]          adaptive, with y
    hs0[ctx] = bit history after y
    h = (h0[ctx] << 1) | y;  if h >= 8192: h = (h & 4095) | 4096;  h0[ctx] = h
    if inrun: RM[BT >> 1] adaptive update with (y == ex);  inrun = (y == ex)
    ctx = 2*ctx + y;  nx = 2*nx + y
```

The byte is `ctx - 256` at the end. In `w1[BT][...]` the 32 weight sets per
bit are 0..15 (in the run, by `rb`) and 16..31 (out of it); `w2` is
`[inrun][b1 >> 4][partial byte]`, 512 sets. Every update uses the values
read before the bit was coded; no two of them touch the same entry.

### 8.4 Model 2

The same structure, with these differences. Its tables take about 182 MB.

**More state** (probabilities start at 32768, the rest at 0):

| name | size | what |
|---|---|---|
| `c5` | `[256][256]` | order 1, slow (rate 6) |
| `hs1` | `[256][256]` bytes | order 1 bit histories |
| `hso2` | `[65536][272]` bytes | bit histories, one per `o2` entry |
| `o4` | `[2^19][16]` | hashed order 4 |
| `s14` | `[65536][272]` | rows of `(b1 << 8 \| b4)` |
| `s56` | `[65536][272]` | rows of `(b6 << 8 \| b5)` |
| `mt4`, `mt6` | `[2^22][2]` bytes | match tables: a byte and a count |
| `map_s` | `[3][256][8]` adaptive | states of `hs0`, `hs1`, `hso2` |
| `d2_model` | `[8][8][2]` adaptive | the `d2` model |
| `m4_model`, `m6_model` | `[16][8][2]` adaptive each | the match models |
| `w3` | `[9][256]` weight sets, 24 slots, 3 inputs | byte mixer 3 |
| `w4` | `[8]` weight sets, 24 slots, 3 inputs | byte mixer 4 |
| `fr2` | `[8192]` | flag counter by run lengths |
| `hb` | 64 bits | the last 8 bytes, `b1` lowest |
| `prl` | | the length of the last run |
| `me4`, `me6` | | the current entries of `mt4` and `mt6`; start at entry 0 |

`w1` and `w2` have 24 slots (3 inputs), `fw1` and `fw2` 16 slots (still
initialised with 7 inputs). `b5 = (hb >> 32) & 255`, `b6 = (hb >> 40) & 255`.

**Code(c).** On a flag of 1, `c0` learns `b1`'s path at rate 2 **and** `c0s`
at rate 5 (both in the same loop). On a byte, `prl = run` before
`lrun[b1] = run`. EndByte becomes:

```
EndByte(c):
    if c != b1:
        for E in (me4, me6):                  // the entry keeps the last byte
            if E.byte == c: E.count = min(E.count + 1, 255)
            else: E.byte = c;  E.count = 0
        d2 = b1
        hd = (hd << 8) | c
    hb = (hb << 8) | c
    b4 = b3;  b3 = b2;  b2 = b1;  b1 = c
    me4 = mt4 entry ((hd & 0xFFFFFFFF) + 1) * 0x9E3779B97F4A7C15 >> 42      // U64, wrapping
    me6 = mt6 entry ((hb & 0xFFFFFFFFFFFF) + 3) * 0xD6E8FEB86659FD93 >> 42
```

**The flag** adds two inputs and a counter:

```
kr2  = fr2[RunBucket(prl) << 9 | q1 << 5 | rr]
x[7] = 256                       // a bias
x[8] = S(kr1)
x[9] = S(kr2)                    // x[10..15] = 0; the weights of x[7..9] start at 0
update kr2 with y at rate 4 (after kr1)
```

`x[0..6]` are as in model 1.

**The byte**, set up once (in addition to model 1's, with `R1`..`R4`, `RO2`,
`O3`, `Q3` as there):

```
R5  = c5[b1];  H1 = hs1[b1]
S14 = the s14 row of (b1 << 8 | b4);  S56 = the s56 row of (b6 << 8 | b5)   // first 16 entries, as O2
x4  = (U32)((b1 << 24 | d2 << 16 | d3 << 8 | d4) * 0x9E3779B1);  x4 = x4 ^ (x4 >> 15)
O4  = o4 slot (U32)(x4 * 0x2C1B3C6D) >> 13
DM  = d2_model[min(run, 7)]
mc4 = me4.byte;  mn4 = min(me4.count, 15);  inm4 = (mc4 != b1)
mc6 = me6.byte;  mn6 = min(me6.count, 15);  inm6 = (mc6 != b1)
ind2 = (d2 != b1)
```

and per bit:

```
if BT == 2: also Q4 = o4 slots starting at 4 * ((U32)((x4 ^ ((U32)(ctx - 3) << 28)) * 0x2545F491) >> 15)
if BT == 4: also S14, S56 move to block 16 + 16*(ctx - 16) as O2 does;  O4 = slot (ctx & 3) of Q4

inputs x[0..8] as in model 1, then:
    x[9]  = S(S14[nx])          x[16] = S(map_s[0][hs0[ctx]][BT].p)
    x[10] = S(S56[nx])          x[17] = S(map_s[1][H1[ctx]][BT].p)
    x[11] = S(O4[nx])           x[18] = S(map_s[2][T2][BT].p),  T2 = hso2[row][k] where O2[nx] is o2[row][k]
    x[12] = S(R5[ctx])          x[19] = S(map_h0[h0[ctx]][BT].p)
    x[13] = match 4, x[14] = match 6, x[15] = d2 model (below);   x[20..23] = 0
    match 4: if inm4: ex4 = (mc4 >> (7 - BT)) & 1;  K4 = m4_model[mn4][BT][inrun ? 1 : 0]
                      v = S(K4.p);  x[13] = ex4 ? v : -v
             else x[13] = 0
    match 6: the same with inm6, mc6, mn6, m6_model, giving ex6, K6, x[14]
    d2:      if ind2: exd = (d2 >> (7 - BT)) & 1;  KD = DM[BT][inrun ? 1 : 0]
                      v = S(KD.p);  x[15] = exd ? v : -v
             else x[15] = 0

mixers:  i1 = Dot(w1[...]), i2 = Dot(w2[...])  as in model 1
         ms4 = inm4 ? 1 + ex4 : 0;  ms6 = inm6 ? 1 + ex6 : 0
         i4 = Dot(w3[ms4*3 + ms6][ctx]);  i5 = Dot(w4[BT])
         p1, p2, p4, p5 = SQ[i1], SQ[i2], SQ[i4], SQ[i5]
         i3 = ((sst[i1] + sst[i2] + sst[i4] + sst[i5]) >> 2) + 2048    // arithmetic shift
then p3, sm, lo, wt, the APMs and p as in model 1's byte mix
training: w1, w2 as in model 1;  Train(w3 set, ((y << 12) - (p4 >> 4)) * 3)
          Train(w4 set, ((y << 12) - (p5 >> 4)) * 7)

updates:
    c0[ctx]                                         rate 3 (not 2)
    R1[ctx]                                         rate 2
    R2, R3, R4 [ctx], O2, O3, O4, S14, S56 [nx]      rate 4
    c0s[ctx]                                        rate 5
    R5[ctx]                                         rate 6
    map_s[0], map_s[1], map_s[2], map_h0 entries      adaptive, with y
    hs0[ctx], H1[ctx], T2 = bit histories after y
    h0[ctx] as in model 1
    if inm4: K4 adaptive with (y == ex4);  inm4 = (y == ex4)
    if inm6: K6 adaptive with (y == ex6);  inm6 = (y == ex6)
    if ind2: KD adaptive with (y == exd);  ind2 = (y == exd)
    if inrun: RM[BT >> 1] adaptive with (y == ex);  inrun = (y == ex)
    ctx = 2*ctx + y;  nx = 2*nx + y
```

As in model 1, nothing is coded or updated for the last bit when `inrun`
still holds (the byte is then `b1 ^ 1`). The `inrun` used in the mixers'
and models' indexes is its value before the bit.

## 9. Checking a decoder

- `bcm selftest` and `tests/api-test.cpp` pin the CRC-32 of coded streams for
  fixed samples, per model; a decoder that decodes them back is right.
- A one-block `BCM2` file and the raw block of the same data, method and
  filter setting hold the same coded bytes except the raw block's last 4
  (its `Flush()`; the file goes on with `Put32(0)` and the CRC). For example
  `bcm a -x- -m1 -b1 file` against `bcmex_compress(data, n, dst, cap, 1, 0)`.
