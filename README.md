# bcm-ex

**A BWT file compressor**: a maintained line of Ilya Muravyov's [BCM], with two
new context-mixing models, the `BCM2` container and reading of every `BCM!`
stream that BCM 1.x wrote. Lossless.

| Component | Status |
|---|---|
| CI | [![CI][ciBadge]][ciLink] |
| Latest release | [![Release][relBadge]][relLink] |

    bcm a file            # -> file.bcm, decoded and compared before it is kept
    bcm x file.bcm        # -> file

bcm-ex compresses one file into one stream that carries the CRC-32 of the
original, checked on every decompression. It reads all BCM 1.x streams byte for
byte, writes the same bytes on every supported platform, and over Silesia its
default model is 1.7% smaller than BCM 2.03.

## What this line adds

- **Two new models.** `-m1` (default) and `-m2` are smaller than BCM 2.03 on
  all 12 Silesia files and on enwik8: Silesia is 1.7% and 2.1% smaller. BCM's
  own model stays as `-m0`.
- **Reads BCM 1.x.** The `BCM!` streams of BCM 1.65 and of bcm-ex 1.x decode
  byte for byte; BCM 2.03 rejects them (`BCM1 is not supported`).
- **An x86 filter that decides for itself**: −15.8% on machine code, applied
  only when the data says it pays (9.4% of a Windows DLL is rewritten, 0.24% of
  a tar of mixed files).
- **Faster decompression and threads.** The inverse BWT is `libsais_unbwt`:
  enwik8 at `-m0 -b100` decompresses in 9.6 s instead of 19 s. `-j#` runs the
  BWT on several threads with the same output.
- **Safe on damaged input.** A corrupt, truncated or forged stream is reported,
  never trusted; BCM 1.65 crashed on Windows (`ptr[-1]` in the inverse BWT).
- **Builds where BCM 1.65 does not**: Linux x86_64, i386 and ARM64; Windows x64
  and x86 (7 SP1 or newer); macOS arm64. One static executable.

## Compatibility

| Stream | Written by | bcm-ex 2.2 reads it |
|---|---|---|
| `BCM!` | BCM 1.65, bcm-ex 1.x | yes, byte for byte |
| `BCM2` method 0 (`-m0`) | bcm-ex 2.0 and later | yes |
| `BCM2` methods 1 and 2 (`-m1`, `-m2`) | bcm-ex 2.1 and later | yes; 2.0 refuses them with `Unsupported method` |

**Every stream any version of bcm-ex or BCM 1.x wrote still decodes**, and the
recorded BCM 1.65 streams in `tests/compat165/` are checked on every push.
`BCM2` is not readable by BCM 1.x or by BCM 2.03. A damaged stream fails its
CRC-32 or a structural check and is reported with exit 1. See
[Compatibility and format][wCompat].

## Install

Release archives for Linux (x86_64, i386, arm64), Windows (x64, x86) and macOS
(arm64), each with one `bcm` executable and no dependencies, plus `SHA256SUMS`.
After downloading an archive and `SHA256SUMS` into one folder:

```sh
sha256sum -c --ignore-missing SHA256SUMS
tar xzf bcm-ex-2.2.1-linux-x86_64.tar.gz
bcm-ex-2.2.1-linux-x86_64/bcm -V
```

On Windows, unzip and run `bcm.exe`. See [Installing][wInstall].

## Using bcm

| Command | What it does |
|---|---|
| `bcm a file...` | compress each to `file.bcm`; the classic `bcm file [out]` still works |
| `bcm x file.bcm...` | decompress to `file` (classic `-d`); a name without `.bcm` needs an output name |
| `bcm t file.bcm...` | decode in memory and check the CRC-32; write nothing (classic `-t`) |
| `bcm info file...` | format, model, block size, memory to decode; `--json` for scripts |
| `bcm bench file...` / `bcm selftest` | speed on this machine / built-in self-check |
| `-m0` / `-m1` / `-m2` | model: BCM's (fastest), mixing (default), stronger mixing |
| `-b#` | block size in MB, 1..2047 (default 16; larger: smaller output, more memory) |
| `-x` / `-x+` / `-x-` | x86 filter: decide from the data (default), always, never |
| `-j#`, `--threads=N` | threads for the BWT (default 4, `0` one per processor up to 8; same output) |
| `-o FILE`, `--output-dir=DIR`, `-c`/`--stdout` | where the output goes |
| `-f`, `--no-verify`, `-n`, `-q` | overwrite, skip the check, dry run, quiet |
| `-V`, `-h` | version and build, help (`bcm a --help` for one command) |

Options go anywhere on the line; more than two files need `--multiple` or
`--output-dir`. `-` reads standard input or writes standard output:
`tar cf - dir | bcm a - -o dir.tar.bcm`. Exit status: 0 success, 1 a file
could not be processed, 2 a usage error, 3 an internal error (a bug), 128 +
the signal when killed. Every option in [doc/CLI.md](doc/CLI.md) and
[Using bcm][wUsing].

## Benchmarks

Silesia (211,938,580 bytes) and enwik8 (100,000,000 bytes), 100 MB blocks,
bcm-ex 2.1 (2.1.1 and 2.2 write the same bytes); sizes do not depend on the machine:

| | bcm-ex 2.0 | **2.1 `-m1`** | **2.1 `-m2`** | BCM 2.03 |
|---|---:|---:|---:|---:|
| Silesia total | 46,105,798 | **45,059,460** | **44,894,070** | 45,848,916 |
| ooffice (Windows DLL) | 2,142,069 | **2,091,636** | **2,083,101** | 2,122,685 |
| enwik8 | 20,789,673 | **20,577,437** | **20,533,317** | 20,722,105 |

enwik8 on a Xeon E5-2697A v4 (Debian 13, gcc 14.2), 4 threads for the BWT
(the models run on one thread), November 2026:

| | compress | decompress | memory |
|---|---:|---:|---:|
| `-m0 -b100` | 11.4 s | 9.6 s | 493 MB |
| `-m1 -b100` | 29.5 s | 31.7 s | 554 MB |
| `-m2 -b100` | 53.7 s | 54.3 s | 667 MB |
| `-m1 -b16` | 29.7 s | 33.2 s | 167 MB |

Over Silesia, `-m1` is 2.3% smaller than `-m0` for about 2.6x the time, and
`-m2` another 0.4% for about 1.8x the time of `-m1`. 16 MB blocks take a third
of the memory of 100 MB blocks at the same speed. Per-file tables and how they
were measured are in [Benchmarks][wBench].

## Safety and robustness

| Case | What bcm-ex does |
|---|---|
| Corrupt or truncated stream | refused with exit 1 (CRC-32 or structural check); no crash |
| Forged header (huge block size) | refused before any memory is reserved |
| Output is the input (same name, hard link or symlink) | refused with exit 1, also with `-f` |
| Interrupted run (Ctrl+C, kill, power loss) | no file under the final name: temporary file, fsync, rename |
| Compression | the new stream is decoded and compared with the input before it is kept |
| Decoder fuzzing | all three models, also under ASan+UBSan, no crash |
| Sanitizers | the whole test suite runs under ASan+UBSan in CI |

What it does not do: repair a damaged stream or authenticate its origin.
Bugs: see [where to report one][wFAQ]. Details in
[Safety and robustness][wSafe].

## Building

A C++11 compiler and `make`; `libsais` is vendored and linked statically.

```sh
make                          # ./bcm, with OpenMP threads if available
make check                    # round trips, 1.x reading, robustness, command line
make windows                  # bcm.exe for Windows x64 (mingw-w64); windows32 for x86
sh tests/check-cross.sh       # every cross build writes the same bytes
make lib                      # build/libbcmex.a, the codec as a library
```

The library ([`src/bcmex.h`](src/bcmex.h)) compresses and decompresses one block
in memory: reentrant, one thread per call, no OpenMP, errors as return values.
Its raw block and the `BCM2` file are specified byte by byte in
[doc/STREAM.md](doc/STREAM.md).

See [Building][wBuild] and [Testing][wTest].

## License

bcm-ex keeps BCM's Apache License 2.0; see [LICENSE](LICENSE). `libsais` is
Ilya Grebnov's, Apache License 2.0 with LLVM Exceptions; see
[third_party/libsais/LICENSE](third_party/libsais/LICENSE). See
[AUTHORS](AUTHORS) and [NOTICE](NOTICE) for the copyright holders.

BCM was created by Ilya Muravyov. The x86 filter follows the BCJ algorithm that
Igor Pavlov published in the LZMA SDK (public domain). BCM's model is kept
unchanged as `-m0`; the mixing models of `-m1` and `-m2` (`src/cm1.h`,
`src/cm2.h`) are new in bcm-ex 2.1.

**bcm-ex** is maintained by Yade Wira Bravo ([@YadeWira](https://github.com/YadeWira)).

[BCM]: https://github.com/FS-make-simple/bcm
[wiki]: https://github.com/YadeWira/bcm-ex/wiki
[wInstall]: https://github.com/YadeWira/bcm-ex/wiki/Installing
[wUsing]: https://github.com/YadeWira/bcm-ex/wiki/Using-bcm
[wCompat]: https://github.com/YadeWira/bcm-ex/wiki/Compatibility-and-format
[wBench]: https://github.com/YadeWira/bcm-ex/wiki/Benchmarks
[wSafe]: https://github.com/YadeWira/bcm-ex/wiki/Safety-and-robustness
[wBuild]: https://github.com/YadeWira/bcm-ex/wiki/Building
[wTest]: https://github.com/YadeWira/bcm-ex/wiki/Testing
[wFAQ]: https://github.com/YadeWira/bcm-ex/wiki/FAQ
[ciBadge]: https://github.com/YadeWira/bcm-ex/actions/workflows/ci.yml/badge.svg "Continuous Integration"
[ciLink]: https://github.com/YadeWira/bcm-ex/actions/workflows/ci.yml
[relBadge]: https://img.shields.io/github/v/release/YadeWira/bcm-ex "Latest release"
[relLink]: https://github.com/YadeWira/bcm-ex/releases/latest
