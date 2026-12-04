#!/bin/sh
#
# bcm-ex command-line tests: the c-ex contract (commands, options, exit
# status, atomic writes, verify, several files).
#
#   sh tests/cli-tests.sh ./bcm
#
# Black-box like run-tests.sh, so it runs on Linux, macOS and the MSYS bash
# on Windows. The stream itself is checked by run-tests.sh.

set -u

BCM=${1:-./bcm}
TMP=${TMPDIR:-/tmp}/bcm-ex-cli-$$
FAILS=0
CHECKS=0

mkdir -p "$TMP" || exit 1
trap 'rm -rf "$TMP"' EXIT INT TERM

HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/lib.sh"

case $BCM in
    /*) ;;
    *) BCM=$(pwd)/$BCM ;;
esac

bad() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }
ok() { CHECKS=$((CHECKS + 1)); }

# expect NAME EXPECTED_STATUS command...
expect() {
    _n=$1; _e=$2; shift 2
    "$@" >"$TMP/out" 2>"$TMP/err"
    _s=$?
    if [ "$_s" = "$_e" ]; then ok; else bad "$_n (expected exit $_e, got $_s: $(head -c 200 "$TMP/err"))"; fi
}

same() { if bcm_same "$2" "$3"; then ok; else bad "$1"; fi; }
exists() { if [ -e "$2" ]; then ok; else bad "$1: $2 is missing"; fi; }
absent() { if [ -e "$2" ]; then bad "$1: $2 should not exist"; else ok; fi; }
contains() { if grep -q -- "$3" "$2" 2>/dev/null; then ok; else bad "$1: no '$3' in the output"; fi; }
no_temps() {
    if ls -a "$2" 2>/dev/null | grep -q 'bcmtmp$'; then bad "$1: a temporary file was left in $2"; else ok; fi
}

cd "$TMP" || exit 1

awk 'BEGIN { for (i = 0; i < 20000; i++) printf "line %d of the cli test, %d\n", i, i * 7 % 13 }' > text
cp text orig

# --- Commands and the classic syntax -----------------------------------------

expect "a compresses" 0 "$BCM" a text
exists "a writes text.bcm" text.bcm
expect "t tests" 0 "$BCM" t text.bcm
rm -f text
expect "x decompresses" 0 "$BCM" x text.bcm
same "x restores the original" orig text
rm -f text.bcm
expect "classic: bcm FILE" 0 "$BCM" text
exists "classic writes FILE.bcm" text.bcm
expect "classic: -t" 0 "$BCM" -t text.bcm
expect "classic: -d IN OUT" 0 "$BCM" -d text.bcm classic.out
same "classic -d restores" orig classic.out
expect "classic: combined -m2b1f" 0 "$BCM" -m2b1f text m2.bcm
expect "x of -m2" 0 "$BCM" x -f m2.bcm -o m2.out
same "-m2 round trip" orig m2.out

# A file named like a command.
cp orig a
expect "./a is a file" 0 "$BCM" ./a
exists "./a gives a.bcm" a.bcm
rm -f a.bcm
expect "a after -- is a file" 0 "$BCM" a -- a
exists "-- a gives a.bcm" a.bcm
expect "options after the files" 0 "$BCM" x a.bcm -o a.out -q
same "options after the files work" orig a.out

# --- Usage errors exit 2 ------------------------------------------------------

expect "no arguments" 2 "$BCM"
expect "a command without files" 2 "$BCM" a
expect "unknown long option" 2 "$BCM" --frobnicate text
expect "unknown short option" 2 "$BCM" -Z text
expect "bad -m" 2 "$BCM" -m7 text
expect "bad -b" 2 "$BCM" -b0 text
expect "bad --threads" 2 "$BCM" --threads=x text
expect "bad --color" 2 "$BCM" --color=sometimes text
expect "three files without --multiple" 2 "$BCM" a text orig a
expect "-o with several inputs" 2 "$BCM" a --multiple text orig -o x.bcm
expect "selftest takes no files" 2 "$BCM" selftest text
expect "stdin needs an output" 2 "$BCM" a -
expect "-d with another command" 2 "$BCM" info -d text.bcm
expect "--help" 0 "$BCM" --help
contains "--help lists the commands" out "selftest"
expect "a --help" 0 "$BCM" a --help
contains "a --help is the command's help" out "Usage: bcm a"
expect "--version" 0 "$BCM" --version
contains "--version names the build" out "build:"
contains "--version names the system" out "system:"

# --- File errors exit 1, and the rest of the files still run -------------------

expect "missing input" 1 "$BCM" a nonexistent
contains "errors name the file" err "bcm: nonexistent:"
rm -f orig.bcm
expect "one bad file in a list" 1 "$BCM" a --multiple nonexistent orig
exists "the good file is still done" orig.bcm
expect "x of a non-bcm file" 1 "$BCM" x -f orig -o junk.out
absent "no output for a non-bcm file" junk.out
expect "x of a name without .bcm" 1 "$BCM" x orig
expect "a directory as input" 1 "$BCM" a .
expect "existing output without -f" 1 "$BCM" a text
expect "existing output with -f" 0 "$BCM" a -f text

# --- Output = input -------------------------------------------------------------

cp orig self
expect "output = input" 1 "$BCM" a -f self self
same "output = input leaves it intact" orig self
expect "-o = input" 1 "$BCM" a -f self -o self
same "-o = input leaves it intact" orig self

# --- Atomic writes, verify, cancel -----------------------------------------------

no_temps "no temporary after success" .
printf 'keep me' > keep.bcm
expect "refused output is untouched" 1 "$BCM" a text -o keep.bcm
if [ "$(cat keep.bcm)" = "keep me" ]; then ok; else bad "a refused output was changed"; fi

# A damaged stream: the CRC fails, and no output file appears under the name.
cp text.bcm dmg.bcm
printf '\377\377\377\377' | dd of=dmg.bcm bs=1 seek=200 conv=notrunc 2>/dev/null
expect "x of a damaged stream" 1 "$BCM" x -f dmg.bcm -o dmg.out
absent "no output for a damaged stream" dmg.out
no_temps "no temporary after a damaged stream" .
expect "t of a damaged stream" 1 "$BCM" t dmg.bcm

expect "a reports verified" 0 "$BCM" a -f text
contains "a verifies by default" out "verified"
expect "a --no-verify" 0 "$BCM" a -f --no-verify text
if grep -q verified out; then bad "--no-verify still verified"; else ok; fi

expect "--dry-run" 0 "$BCM" a -n orig -o dry.bcm
absent "--dry-run writes nothing" dry.bcm

expect "--max-output refuses a big output" 1 "$BCM" x -f text.bcm -o big.out --max-output=1K
absent "--max-output leaves no output" big.out
expect "--max-memory refuses" 1 "$BCM" x -f text.bcm -o big.out --max-memory=1M
expect "--max-output that fits" 0 "$BCM" x -f text.bcm -o fits.out --max-output=10M
same "--max-output that fits restores" orig fits.out

mkdir -p od
expect "--output-dir with several inputs" 0 "$BCM" a --output-dir=od text orig
exists "--output-dir: first" od/text.bcm
exists "--output-dir: second" od/orig.bcm
expect "x --output-dir" 0 "$BCM" x --output-dir od od/text.bcm
same "x --output-dir restores" orig od/text

case $(uname -s 2>/dev/null) in
    MINGW*|MSYS*|CYGWIN*) ;;   # no POSIX signals to send
    *)
        awk 'BEGIN { srand(7); for (i = 0; i < 3000000; i++) printf "%d %d\n", rand() * 1e6, i }' > large
        "$BCM" a -m2 -j1 large >/dev/null 2>&1 &
        _p=$!
        _i=0
        while [ $_i -lt 50 ] && ! ls -a | grep -q 'large.*bcmtmp$'; do
            _i=$((_i + 1)); sleep 0.1 2>/dev/null || sleep 1
        done
        kill -TERM $_p 2>/dev/null
        wait $_p
        _s=$?
        if [ $_s = 143 ]; then ok; else bad "SIGTERM: expected exit 143, got $_s"; fi
        absent "SIGTERM leaves no output" large.bcm
        no_temps "SIGTERM leaves no temporary" .
        rm -f large
        ;;
esac

# --clean-temps removes an old temporary of a process that is gone.
: > .old.bcm.999999.bcmtmp
touch -t 200001010000 .old.bcm.999999.bcmtmp 2>/dev/null
expect "--clean-temps" 0 "$BCM" a -f --clean-temps text
absent "--clean-temps removed the old temporary" .old.bcm.999999.bcmtmp

# --- Standard streams --------------------------------------------------------------

if [ "$(printf 'a\nb\n' | wc -c | tr -d ' ')" = 4 ]; then
    "$BCM" a --stdout text 2>"$TMP/err" > piped.bcm
    _s=$?
    if [ $_s = 0 ]; then ok; else bad "a --stdout exit $_s"; fi
    contains "a --stdout says it is not verified" err "not verified"
    "$BCM" x - - < piped.bcm > piped.out 2>/dev/null
    same "stdin to stdout" orig piped.out
    "$BCM" a -c --verify text 2>/dev/null > piped2.bcm
    same "--stdout --verify writes the same stream" piped.bcm piped2.bcm
    "$BCM" x -c text.bcm 2>/dev/null | head -c 10 > /dev/null
    ok
fi

# --- Fixes from the 2.2 review --------------------------------------------------------

# -o - is standard output: the report must not end up in the data.
"$BCM" x text.bcm -o - > dash.out 2>/dev/null
same "x -o - writes only the data" orig dash.out
"$BCM" a text -o - > dash.bcm 2>/dev/null
expect "a -o - writes only the stream" 0 "$BCM" t dash.bcm

# A device is written in place: never replaced, no -f needed.
if [ -c /dev/null ]; then
    expect "x to /dev/null" 0 "$BCM" x text.bcm -o /dev/null
    if [ -c /dev/null ]; then ok; else bad "/dev/null is no longer a device"; fi
fi
# MSYS2's mkfifo makes a FIFO that only MSYS programs see; the native bcm.exe
# would write a plain file and the reader would wait forever.
case $(uname -s 2>/dev/null) in MINGW*|MSYS*|CYGWIN*) windows=yes ;; *) windows=no ;; esac
if [ $windows = no ] && bcm_have mkfifo && mkfifo fifo 2>/dev/null; then
    cat fifo > fifo.out &
    expect "x into a FIFO" 0 "$BCM" x -f text.bcm -o fifo
    wait
    if [ -p fifo ]; then ok; else bad "the FIFO was replaced by a file"; fi
    same "the FIFO carried the data" orig fifo.out
    rm -f fifo
fi

# A name near the file system's limit still compresses (the temporary is shortened).
long=nnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnn
# On Windows the full path passes MAX_PATH (260) here: bcm adds the \\?\ prefix.
if cp orig "$long" 2>/dev/null; then
    expect "a long file name" 0 "$BCM" a "$long"
    exists "a long file name gives its .bcm" "$long.bcm"
    rm -f "$long" "$long.bcm"
fi

# Sizes that are not numbers, or too large, are usage errors.
expect "--max-output=nan" 2 "$BCM" x -n text.bcm -o zz --max-output=nan
expect "--max-output=inf" 2 "$BCM" x -n text.bcm -o zz --max-output=inf
expect "--max-output too large" 2 "$BCM" x -n text.bcm -o zz --max-output=99999999999G

# --max-memory applies to BCM! streams too (checked at their first block).
old=$(ls "$HERE"/compat165/*.bcm 2>/dev/null | head -1)
if [ -n "$old" ] && [ -f "$old" ]; then
    expect "--max-memory on a BCM! stream" 1 "$BCM" x -f "$old" -o old.out --max-memory=1
    absent "--max-memory on BCM! leaves no output" old.out
fi

# --- info and --json ----------------------------------------------------------------

expect "info of a stream" 0 "$BCM" info text.bcm
contains "info names BCM2" out "BCM2"
expect "info of a non-bcm file" 0 "$BCM" info orig
contains "info says it is not bcm" out "not a bcm stream"
expect "info of a missing file" 1 "$BCM" info nonexistent
expect "info --json" 0 "$BCM" info --json text.bcm orig
if [ "$(wc -l < out | tr -d ' ')" = 2 ]; then ok; else bad "info --json: one line per file"; fi
contains "info --json fields" out '"format":"BCM2","method":1'
contains "info --json non-bcm" out '"bcm":false'

# --- bench and selftest ---------------------------------------------------------------

expect "bench" 0 "$BCM" bench -m0 -b1 text
contains "bench reports speeds" out "MB/s"
expect "bench -j0" 0 "$BCM" bench -m0 -b1 -j0 text
_t=$(grep -oE '[0-9]+ threads?:' out | grep -oE '^[0-9]+')
if [ -n "$_t" ] && [ "$_t" -ge 1 ] && [ "$_t" -le 8 ]; then ok; else bad "-j0 uses 1 to 8 threads, got '$_t'"; fi
expect "selftest" 0 "$BCM" selftest
contains "selftest passes" out "all 15 checks passed"

# --- Presentation -----------------------------------------------------------------------

expect "--color=always" 1 "$BCM" --color=always x nonexistent.bcm
if grep -q "$(printf '\033')" err; then ok; else bad "--color=always gives no colour"; fi
expect "no colour into a file" 1 "$BCM" x nonexistent.bcm
if grep -q "$(printf '\033')" err; then bad "colour codes in a redirected stderr"; else ok; fi
expect "-q is quiet" 0 "$BCM" a -f -q text
if [ -s out ] || [ -s err ]; then bad "-q printed something"; else ok; fi
expect "-qq hides errors" 1 "$BCM" -qq x nonexistent.bcm
if [ -s err ]; then bad "-qq printed an error"; else ok; fi

no_temps "no temporary at the end" .

if [ "$FAILS" -ne 0 ]; then
    echo "$FAILS of $((CHECKS + FAILS)) command-line checks FAILED"
    exit 1
fi
echo "all $CHECKS command-line checks passed"
exit 0
