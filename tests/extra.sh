#!/usr/bin/env bash
# The three checks the release review asked for. Each one pins a failure mode the main regression
# cannot reach:
#
#   1. a package whose bytes were damaged after it was built - it must say so and leave nothing
#      behind, and it must not be talked into extracting anyway;
#   2. a settings file that came back from an editor in the ANSI code page, which is what happens
#      when a user edits settings.ini by hand (the R-1 finding);
#   3. a folder where every file is already compressed, so the solid stream is empty and the whole
#      data area is the verbatim region - the kSolidStored branch;
#   4. the three architecture modes - what the header claims has to match the stub that carries it,
#      and a mismatch has to be a packing error rather than a package that dies on the user's
#      machine. The 32-bit stub is the one thing the 64-bit build cannot exercise on its own.
#
# Nothing here builds anything: run ./build.sh first. Everything it writes goes to build/extra.
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT="$ROOT/build/extra"
STUB="$ROOT/build/stub.exe"
STUB32="$ROOT/build/stub32.exe"
PACK="$ROOT/build/pack_cli.exe"
PROBE="$ROOT/build/settings_probe.exe"
SAMPLE="$ROOT/tests/sample"

fails=0
pass() { echo "  ok   $*"; }
fail() { echo "  FAIL $*"; fails=$((fails + 1)); }

# The Windows tools and the stub take Windows paths; the shell speaks POSIX ones.
W() { cygpath -w "$1"; }

# The stub parses its switches itself, but MSYS rewrites any argument that looks like a path
# ("/dir=C:\..." becomes "C:/Program Files/Git/dir=..."), so the conversion is switched off for the
# call. /no-run keeps the test from starting the packaged program.
run_sfx() {
    MSYS2_ARG_CONV_EXCL='*' "$1" "/dir=$(W "$2")" /no-run
}

echo "[1/4] damaged packages"
if [ ! -x "$STUB" ] || [ ! -x "$STUB32" ] || [ ! -x "$PACK" ] || [ ! -x "$PROBE" ] || [ ! -f "$SAMPLE/bin/hello.exe" ]; then
    echo "build/stub.exe, build/stub32.exe, build/pack_cli.exe, build/settings_probe.exe or tests/sample/bin/hello.exe missing - run ./build.sh first" >&2
    exit 2
fi
rm -rf "$OUT"
mkdir -p "$OUT"
cp -r "$SAMPLE" "$OUT/src"

# One good package to damage. It is built silent and run with /no-run, so a healthy copy closes its
# own window the moment the last file is written: a process that is still alive after the extraction
# should have finished is therefore sitting on the error card, which is exactly the report a damaged
# package owes the user. Nothing on disk is the other half of the promise - whatever was created
# before the damage was noticed has to be rolled back.
if "$PACK" "$(W "$STUB")" "$(W "$OUT/src")" "$(W "$OUT/Smoke.exe")" "$(W "$OUT/never")" \
        '' '' std - - '--opts=silent' >"$OUT/pack.log" 2>&1; then
    pass "packed $(stat -c %s "$OUT/Smoke.exe") bytes to damage"
else
    fail "pack_cli failed"
    tail -3 "$OUT/pack.log"
fi

for what in footer-crc meta-size solid-comp; do
    exe="$OUT/bad-$what.exe"
    if python "$ROOT/tests/corrupt.py" "$(W "$OUT/Smoke.exe")" "$(W "$exe")" "$what" >"$OUT/$what.log" 2>&1; then
        pass "$what: $(tail -1 "$OUT/$what.log" | sed 's/^ *//')"
    else
        fail "$what: corrupt.py failed"
        tail -2 "$OUT/$what.log"
        continue
    fi

    run_sfx "$(W "$exe")" "$OUT/damaged-$what" >/dev/null 2>&1 &
    sleep 3
    if tasklist //FI "IMAGENAME eq bad-$what.exe" 2>/dev/null | grep -q "bad-$what.exe"; then
        pass "$what: extractor stopped on the error card"
        taskkill //IM "bad-$what.exe" //F >/dev/null 2>&1
    else
        # It exited on its own, which a silent package only does after a clean extraction.
        fail "$what: extractor finished as if the package were intact"
    fi

    left=$(find "$OUT/damaged-$what" -mindepth 1 2>/dev/null | wc -l)
    if [ "$left" -eq 0 ]; then
        pass "$what: nothing left on disk"
    else
        fail "$what: $left file(s) left behind"
        find "$OUT/damaged-$what" -mindepth 1 2>/dev/null | head -5
    fi
done

echo "[2/4] settings file saved in the ANSI code page"
if "$PROBE"; then
    pass "settings probe passed"
else
    fail "settings probe failed"
fi

echo "[3/4] folder with nothing left to compress"
# Random bytes stand in for a JPEG or an MP4: what matters is that the encoder finds no gain in them
# at all, because then every file goes to the verbatim region and the solid stream is empty.
mkdir -p "$OUT/raw"
head -c 200000 /dev/urandom > "$OUT/raw/photo.jpg"
head -c 150000 /dev/urandom > "$OUT/raw/clip.mp4"
head -c 16000 /dev/urandom > "$OUT/raw/packed.zip"
if "$PACK" "$(W "$STUB")" "$(W "$OUT/raw")" "$(W "$OUT/Raw.exe")" "$(W "$OUT/extract-raw")" \
        '' '' max - - '--opts=silent' >"$OUT/raw.log" 2>&1; then
    pass "packed $(stat -c %s "$OUT/Raw.exe") bytes, $(grep -o 'comp=[0-9]*' "$OUT/raw.log" | tail -1)"
else
    fail "pack_cli failed on the all-stored folder"
    tail -3 "$OUT/raw.log"
fi
if python "$ROOT/tools/dump_fpk.py" "$(W "$OUT/Raw.exe")" >"$OUT/raw-dump.log" 2>&1; then
    if grep -q 'SolidHead codec=1' "$OUT/raw-dump.log"; then
        pass "data area is the stored form ($(grep -o 'SolidHead.*' "$OUT/raw-dump.log"))"
    else
        fail "expected a stored data area, got: $(grep -o 'SolidHead.*' "$OUT/raw-dump.log")"
    fi
else
    fail "dump_fpk failed"
    tail -3 "$OUT/raw-dump.log"
fi
if run_sfx "$(W "$OUT/Raw.exe")" "$OUT/extract-raw" >"$OUT/run-raw.log" 2>&1; then
    pass "extracted"
else
    fail "extraction returned $?"
    tail -3 "$OUT/run-raw.log"
fi
if diff -r -q "$OUT/raw" "$OUT/extract-raw" >/dev/null 2>&1; then
    pass "content identical"
else
    fail "content differs"
    diff -r -q "$OUT/raw" "$OUT/extract-raw" 2>&1 | head -5
fi

echo "[4/4] architecture modes"
# The header carries the architecture, but the bytes that open the package carry it too: the stub
# itself is a PE image with its own machine type. Two things can go wrong and both are silent at
# run time - a 32-bit stub in a package labelled 64-bit, and the reverse - so every combination is
# pinned here. dump_fpk reports both the stub's machine type and the header's arch field, which is
# what makes the two halves comparable in one line of output.
cp -r "$SAMPLE" "$OUT/arch-src"
cp "$SAMPLE/bin/hello.exe" "$OUT/arch-src/bin/hello64.exe"

# expect_arch <label> <stub> <arch flag> [extra args...] -> packs, then checks dump_fpk agrees.
expect_arch() {
    local label="$1" stub="$2" flag="$3"
    shift 3
    local exe="$OUT/arch-$label.exe"
    if ! "$PACK" "$(W "$stub")" "$(W "$OUT/arch-src")" "$(W "$exe")" "$(W "$OUT/extract-$label")" \
            bin/hello.exe '' std - - '--opts=silent' "--arch=$flag" "$@" >"$OUT/arch-$label.log" 2>&1; then
        fail "$label: pack_cli refused a matching stub"
        tail -2 "$OUT/arch-$label.log"
        return
    fi
    if ! python "$ROOT/tools/dump_fpk.py" "$(W "$exe")" >"$OUT/arch-$label-dump.log" 2>&1; then
        fail "$label: dump_fpk failed"
        tail -3 "$OUT/arch-$label-dump.log"
        return
    fi
    local pe arch
    pe=$(grep -o 'pe=0x[0-9a-f]* [^(]*' "$OUT/arch-$label-dump.log" | head -1 | sed 's/ *$//')
    arch=$(grep -o 'config arch=[a-z0-9-]*' "$OUT/arch-$label-dump.log" | head -1)
    local want_pe
    case "$flag" in
        x64) want_pe="pe=0x8664 x86-64" ;;
        *)   want_pe="pe=0x014c i386" ;;
    esac
    local want_arch
    case "$flag" in
        x64)  want_arch="config arch=x64-only" ;;
        x86)  want_arch="config arch=x86-only" ;;
        dual) want_arch="config arch=dual" ;;
    esac
    if [ "$pe" = "$want_pe" ]; then pass "$label: $pe"; else fail "$label: expected '$want_pe', got '$pe'"; fi
    if [ "$arch" = "$want_arch" ]; then pass "$label: $arch"; else fail "$label: expected '$want_arch', got '$arch'"; fi
}

# expect_mismatch <label> <stub> <arch flag> <what the detail should name>
expect_mismatch() {
    local label="$1" stub="$2" flag="$3" want="$4"
    local exe="$OUT/arch-bad-$label.exe"
    if "$PACK" "$(W "$stub")" "$(W "$OUT/arch-src")" "$(W "$exe")" "$(W "$OUT/extract-bad-$label")" \
            bin/hello.exe '' std - - '--opts=silent' "--arch=$flag" >"$OUT/arch-bad-$label.log" 2>&1; then
        fail "$label: a mismatched stub was accepted"
        rm -f "$exe"
    elif grep -q "error=2 .*detail=$want" "$OUT/arch-bad-$label.log"; then
        pass "$label: rejected ($(grep -o 'detail=.*' "$OUT/arch-bad-$label.log" | head -1))"
    else
        fail "$label: rejected for the wrong reason: $(tail -1 "$OUT/arch-bad-$label.log")"
    fi
}

expect_arch x64 "$STUB" x64
expect_arch x86 "$STUB32" x86
expect_arch dual "$STUB32" dual --run64=bin/hello64.exe

# A dual package has to name the 64-bit launcher, or it is just an x86 package wearing a label.
if grep -q "config run64='bin.*hello64.exe'" "$OUT/arch-dual-dump.log"; then
    pass "dual: header names the 64-bit launcher"
else
    fail "dual: header has no 64-bit launcher ($(grep -o "config run64=.*" "$OUT/arch-dual-dump.log" | head -1))"
fi
if grep -q "config run='bin.*hello.exe'" "$OUT/arch-dual-dump.log"; then
    pass "dual: header names the 32-bit launcher"
else
    fail "dual: header has no 32-bit launcher"
fi

# The mismatches. error=2 is StubArchMismatch; the detail names the stub that was handed in.
expect_mismatch x64-stub-x86 "$STUB" x86 x86
expect_mismatch x86-stub-x64 "$STUB32" x64 x64

# The 32-bit stub still has to extract on a 64-bit machine (WOW64), otherwise "32-bit support"
# would only be true on hardware nobody tests with.
if run_sfx "$(W "$OUT/arch-x86.exe")" "$OUT/extract-x86" >"$OUT/arch-x86-run.log" 2>&1; then
    pass "x86: extracted under WOW64"
else
    fail "x86: extraction returned $?"
    tail -3 "$OUT/arch-x86-run.log"
fi
if diff -r -q "$OUT/arch-src" "$OUT/extract-x86" >/dev/null 2>&1; then
    pass "x86: content identical"
else
    fail "x86: content differs"
    diff -r -q "$OUT/arch-src" "$OUT/extract-x86" 2>&1 | head -5
fi
if run_sfx "$(W "$OUT/arch-dual.exe")" "$OUT/extract-dual" >"$OUT/arch-dual-run.log" 2>&1; then
    pass "dual: extracted under WOW64"
else
    fail "dual: extraction returned $?"
    tail -3 "$OUT/arch-dual-run.log"
fi
if diff -r -q "$OUT/arch-src" "$OUT/extract-dual" >/dev/null 2>&1; then
    pass "dual: content identical"
else
    fail "dual: content differs"
    diff -r -q "$OUT/arch-src" "$OUT/extract-dual" 2>&1 | head -5
fi

echo "[summary]"
if [ $fails -eq 0 ]; then
    echo "all extra checks passed"
    exit 0
fi
echo "$fails check(s) failed"
exit 1
