# bcm command line (bcm-ex 2.2)

bcm-ex follows the command-line contract of the c-ex family. The classic
syntax of BCM 1.65 (`bcm [-d|-t] infile [outfile]`) still works unchanged.

```
bcm [command] [options] FILE...
bcm [options] infile [outfile]
```

## Commands

| Command | What it does | Classic form |
| --- | --- | --- |
| `a FILE...` | compress `FILE` to `FILE.bcm` (the default with no command) | `bcm FILE` |
| `x FILE.bcm...` | decompress to `FILE` | `bcm -d FILE.bcm` |
| `t FILE.bcm...` | decode in memory and check the CRC-32; writes nothing | `bcm -t FILE.bcm` |
| `info FILE...` | format, model, filter, block size, memory to decode | none |
| `bench FILE...` | compress and decompress through a temporary file and report the speeds | none |
| `selftest` | built-in samples through every model, each stream compared with the pinned one | none |
| `--version`, `-V` | version, compiler, architecture, OpenMP, SIMD, system | none |
| `--help`, `-h` | help; `bcm COMMAND --help` shows the help for one command | none |

bcm has no `list` command: a `.bcm` file holds exactly one file, and its name
is not stored (an exception the c-ex standard allows in §4.10).

**Command or file.** If the first bare argument is a command name, it is the
command. To compress a file called `a`, `x`, `t`, `info`, `bench` or
`selftest`, write `./a`, or put it after `--` (`bcm a -- a`).

## Options

Options can appear anywhere on the line, before or after the files; `--` ends
the options. Short options combine as in BCM 1.65: `-m2b100f` is
`-m2 -b100 -f`. Digits on their own (`-9`) are accepted and ignored, as 1.65
did. The values of BCM's own options are glued as in 1.65 (`-b16`, `-j8`,
`-m2`); the values of the new ones are separate (`-o FILE`) or follow `=`
(`--threads=8`, `--threads 8`).

| Option | Meaning |
| --- | --- |
| `-m0`, `-m1`, `-m2` | model: BCM's original, mixing (default), strong mixing |
| `-b#` | block size in MB, 1 to 2047 (default 16) |
| `-x`, `-x+`, `-x-` | x86 filter: decide from the data (default), always, never |
| `-j#`, `--threads=N` | threads, 0 to 256 (default 4; 0 means one per processor, at most 8: more threads only spin and do not make it faster). The output is the same with any number of threads |
| `-o FILE`, `--output=FILE` | output name (one input only) |
| `--output-dir=DIR` | put the outputs in DIR |
| `-c`, `--stdout` | write to standard output |
| `-` | as the input: read standard input; as the output: standard output |
| `-f`, `--force` | replace an existing output. Never the input itself |
| `--multiple` | every argument is an input (needed for more than two) |
| `--verify` / `--no-verify` | `a`: decode the output and compare it with the input before keeping it. On by default for files, off for `--stdout` |
| `--no-sync` | skip the fsync of the output and its directory |
| `--max-output=SIZE` | `x`, `t`: stop when the output would exceed SIZE |
| `--max-memory=SIZE` | `x`, `t`: refuse a stream that needs more memory to decode than SIZE |
| `--clean-temps` | remove `.NAME.PID.bcmtmp` files over an hour old whose process is gone |
| `-n`, `--dry-run` | say what would be done, write nothing |
| `-q`, `--quiet` | no reports or warnings; `-qq`: no error messages either |
| `--json` | `info`: one JSON object per file, one per line |
| `--color=auto\|always\|never` | colour in messages (default: only on a terminal) |
| `--progress=auto\|always\|never`, `--no-progress` | progress bar on stderr (default: only on a terminal) |

SIZE is a number of bytes, optionally followed by `K`, `M` or `G` (powers of
1024).

## Inputs and outputs

- One input: `bcm a FILE` writes `FILE.bcm`, and `bcm x FILE.bcm` writes `FILE`.
  A name that does not end in `.bcm` needs an output name (`bcm x FILE OUT` or
  `-o OUT`).
- Two arguments without `--multiple` are `IN OUT`, as in BCM 1.65. An `OUT` of
  `-` means standard output.
- More than two arguments need `--multiple` or `--output-dir`; otherwise the
  run is a usage error (exit 2), not a guess.
- With several files, bcm goes on after a file fails, and exits 1 at the end.
- Reading standard input needs an output name or `--stdout`.

## What a write guarantees

1. **The input is never the output.** bcm compares the files themselves
   (device and inode; on Windows, volume and file ID), not their names: the
   same name, a hard link, a symlink, or standard input redirected from the
   output are all refused with exit 1, also with `-f`.
2. **An existing output is kept** unless `-f` is given. On a terminal bcm asks;
   anywhere else (a script, a pipe, a cron job) it refuses with exit 1.
3. **Atomic replacement.** The data goes to `.NAME.PID.bcmtmp` in the output's
   directory. It is flushed and fsynced, then renamed to its final name, and
   the directory is fsynced. Without `-f` the rename refuses to replace a
   file that appeared in the meantime. On Windows the rename is `MoveFileExW`
   with `MOVEFILE_WRITE_THROUGH`.
4. **Compression is verified.** Before the rename, `a` decodes the new stream
   and compares it byte by byte with the input. A difference is a bug in
   bcm-ex: the output is not kept and the exit status is 3. Verify about
   doubles the time (it adds one decompression); `--no-verify` skips it.
5. **Decompression is checked** against the CRC-32 stored in the stream before
   the output gets its final name. A damaged stream leaves no output file.
6. **Interruptions leave nothing behind.** Ctrl+C, SIGTERM or SIGHUP delete the
   temporary file; no file is left under the final name. The exit status is
   128 + the signal (130, 143, 129); on Windows Ctrl+C ends the process with
   `STATUS_CONTROL_C_EXIT`.
7. **The input's timestamps** are copied to the output.
8. **Devices and FIFOs are written in place.** An output such as `/dev/null`,
   a named pipe or Windows' `NUL` is opened and written directly: there is no
   temporary file, nothing is renamed over it, and no `-f` is needed, since
   nothing is replaced. `a` cannot read such an output back, so it is not
   verified.
9. **An input that changes while it is compressed** (a log being written) is
   detected by comparing its size and modification time before and after:
   the run fails with exit 1 and keeps nothing, instead of reporting a verify
   mismatch as a bug.

What each command checks:

| Command | Checks |
| --- | --- |
| `a` FILE | the new stream decodes, and its output is byte-identical to FILE |
| `a` from a pipe or a FIFO given by name | the new stream decodes and its CRC-32 matches (the input cannot be read twice) |
| `x`, `t` | the header, the block structure, the size limits, then the CRC-32 of the whole output |

With `--stdout` the data is streamed. `a --stdout` does not verify by default
and says so on stderr. With `--verify` the stream is first written to a
temporary file in the system's temporary directory, verified, then copied to
standard output. `x --stdout` writes as it decodes, and a CRC error at the end
gives exit 1 with a warning that part of the output was already written.

## Determinism

The same input, model (`-m`), block size (`-b`) and x86 decision (`-x`) give
the same bytes on every platform bcm-ex is built for: 32 and 64 bits, x86 and
ARM, Linux, Windows and macOS, with any number of threads (`-j` changes only
the speed). `bcm selftest` checks this on the machine it runs on, against
stream checksums pinned in the source; CI checks every cross build.

## Exit status

| Status | Meaning |
| --- | --- |
| 0 | every file was processed |
| 1 | at least one file could not be processed (missing, damaged, refused, write error) |
| 2 | usage error: unknown option, value out of range, wrong number of files |
| 3 | internal error: a bug in bcm-ex (for example a verify mismatch). Please report it with the output of `bcm -V` |
| 128 + N | killed by signal N (130 Ctrl+C, 143 SIGTERM, 129 SIGHUP, 141 a closed pipe) |

## Messages

- Errors and warnings go to stderr as `bcm: FILE: message`.
- The one-line report per file goes to stdout, or to stderr when the data is
  on stdout.
- Colour is decided separately for stdout and stderr: only on a terminal,
  never with `NO_COLOR` set or `TERM=dumb`. On Windows only when the console
  accepts VT sequences (Windows 10 and newer); Windows 7 gets plain text.
- The progress bar is drawn on stderr only when stderr is a terminal and
  neither `-q` nor `--json` is given. It is redrawn at most every 100 ms and
  only after another 1%. Unicode blocks are used only on a UTF-8 console;
  otherwise `#` and `-`.
- On Windows the arguments are read as UTF-16 and files are opened with the
  wide API, so non-ASCII names work on any code page. Wildcards (`*.bcm`),
  which `cmd.exe` passes through unexpanded, are expanded by bcm itself.
- On Windows paths longer than 260 characters (`MAX_PATH`) work: bcm passes
  them to the system with the `\\?\` prefix, without needing the
  long-path setting of Windows 10.

## Testing

`tests/cli-tests.sh` checks this contract on every platform CI builds, and
`tests/run-tests.sh` the streams. Before the release that ships this command
line, it was also run through `testillo probar`, the family's CLI tester, and
by hand on Windows 7 (x86 and x64) and Windows 10.

## Examples

```sh
bcm a big.tar                       # big.tar.bcm, verified
bcm a -m2 -b256 big.tar             # stronger model, 256 MB blocks
bcm x big.tar.bcm                   # big.tar
bcm t *.bcm                         # check them all
bcm a --multiple -q *.log           # one .bcm per log, quietly
bcm a --output-dir=/backup *.db     # outputs in /backup
tar cf - dir | bcm a - -o dir.tar.bcm
bcm x --stdout dir.tar.bcm | tar xf -
bcm info --json *.bcm               # one JSON object per line
bcm x --max-memory=512M --max-output=10G untrusted.bcm
```
