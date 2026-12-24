#!/usr/bin/env bash
# End-to-end regression: pack a tree, extract it, and compare the result byte for byte - once with a
# plain package and once with a fake certificate table appended, because a signed package is the case
# where the archive footer is no longer the last thing in the file.
#
# Nothing here builds anything: run ./build.sh first. Everything it writes goes to build/regress.
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT="$ROOT/build/regress"
STUB="$ROOT/build/stub.exe"
PACK="$ROOT/build/pack_cli.exe"
SAMPLE="$ROOT/tests/sample"

fails=0
pass() { echo "  ok   $*"; }
fail() { echo "  FAIL $*"; fails=$((fails + 1)); }

# The Windows tools and the stub take Windows paths; the shell speaks POSIX ones.
W() { cygpath -w "$1"; }

# The stub parses its switches itself, but MSYS rewrites any argument that looks like a path
# ("/dir=C:\..." becomes "C:/Program Files/Git/dir=..."), so the conversion is switched off for the
# call. /no-run keeps the test from starting the packaged program; the package itself is built
# silent (see pack_args), so it exits on its own once the last file is written instead of waiting
# on its completion card.
run_sfx() {
    MSYS2_ARG_CONV_EXCL='*' "$1" "/dir=$(W "$2")" /no-run
}

# Positional arguments of pack_cli up to --opts: run_args, level, icon and version are all left
# at their defaults.
pack_args=('bin\hello.exe' '' '' '' '' '--opts=silent')

# Compares a source tree with what the package produced: same file list, same bytes, same modified
# time. Directory timestamps are deliberately not compared - Windows does not preserve them on
# creation, and no user-visible behaviour depends on them.
compare_tree() {
    local src="$1" dst="$2" label="$3"
    # The junk fixtures are expected to be missing from the package, so they are excluded here.
    local junkx=(-x Thumbs.db -x ehthumbs_vista.db -x desktop.ini -x '~$*')
    if diff -r -q "${junkx[@]}" "$src" "$dst" >/dev/null 2>&1; then
        pass "$label: content identical"
    else
        fail "$label: content differs"
        diff -r -q "${junkx[@]}" "$src" "$dst" 2>&1 | head -5
    fi

    local bad=0
    while IFS= read -r rel; do
        case "$(basename "$rel")" in Thumbs.db|ehthumbs_vista.db|desktop.ini|'~$'*) continue ;; esac
        local a b
        a=$(stat -c %Y "$src/$rel")
        b=$(stat -c %Y "$dst/$rel" 2>/dev/null || echo missing)
        if [ "$a" != "$b" ]; then
            fail "$label: mtime not restored: $rel ($a != $b)"
            bad=1
            break
        fi
    done < <(cd "$src" && find . -type f -printf '%P\n')
    [ $bad -eq 0 ] && pass "$label: modified times restored"
}

echo "[1/4] preparing"
if [ ! -x "$STUB" ] || [ ! -x "$PACK" ] || [ ! -f "$SAMPLE/bin/hello.exe" ]; then
    echo "build/stub.exe, build/pack_cli.exe or tests/sample/bin/hello.exe missing - run ./build.sh first" >&2
    exit 2
fi
rm -rf "$OUT"
mkdir -p "$OUT"
# A copy, so the fixtures can be given fixed timestamps and a read-only file without touching the
# repository.
cp -r "$SAMPLE" "$OUT/src"
find "$OUT/src" -type f -exec touch -d '2020-01-02 03:04:05' {} +
attrib +R "$(W "$OUT/src/data/zero.dat")" >/dev/null
# What Explorer and Office leave in a folder that has been browsed and edited. They must not end
# up in the package.
echo cache > "$OUT/src/Thumbs.db"
echo cache > "$OUT/src/data/ehthumbs_vista.db"
echo "[.ShellClassInfo]" > "$OUT/src/中文目录/desktop.ini"
echo lock > "$OUT/src/"'~$readme.txt'
pass "fixtures in build/regress/src"

echo "[2/4] plain package"
if "$PACK" "$(W "$STUB")" "$(W "$OUT/src")" "$(W "$OUT/Smoke.exe")" \
        "$(W "$OUT/extract-plain")" "${pack_args[@]}" >"$OUT/pack1.log" 2>&1; then
    pass "packed $(stat -c %s "$OUT/Smoke.exe") bytes"
else
    fail "pack_cli failed"
    tail -3 "$OUT/pack1.log"
fi
if grep -q 'junk=4' "$OUT/pack1.log"; then
    pass "system files left out of the package"
else
    fail "system files were not all excluded: $(grep -o 'junk=[0-9]*' "$OUT/pack1.log")"
fi

if run_sfx "$(W "$OUT/Smoke.exe")" "$OUT/extract-plain" >"$OUT/run1.log" 2>&1; then
    pass "extracted"
else
    fail "extraction returned $?"
    tail -3 "$OUT/run1.log"
fi
compare_tree "$OUT/src" "$OUT/extract-plain" "plain"
if [ -e "$OUT/extract-plain/Thumbs.db" ] || [ -e "$OUT/extract-plain/中文目录/desktop.ini" ]; then
    fail "a system file was extracted"
else
    pass "no system file in the extracted tree"
fi
[ -d "$OUT/extract-plain/data/empty_dir" ] && pass "empty directory created" || fail "empty directory missing"
if [ -f "$OUT/extract-plain/中文目录/说明文件.txt" ]; then
    pass "non-ASCII names preserved"
else
    fail "non-ASCII names mangled"
fi
attrib "$(W "$OUT/extract-plain/data/zero.dat")" 2>/dev/null | grep -q ' R ' \
    && pass "read-only attribute restored" || fail "read-only attribute lost"

echo "[3/4] package with a certificate table appended"
if python "$ROOT/tools/fake_sign.py" "$(W "$OUT/Smoke.exe")" "$(W "$OUT/SmokeSigned.exe")" >"$OUT/sign.log" 2>&1; then
    pass "$(tail -1 "$OUT/sign.log")"
else
    fail "fake_sign failed"
fi
if run_sfx "$(W "$OUT/SmokeSigned.exe")" "$OUT/extract-signed" >"$OUT/run2.log" 2>&1; then
    pass "extracted"
else
    fail "extraction of the signed package returned $?"
    tail -3 "$OUT/run2.log"
fi
compare_tree "$OUT/src" "$OUT/extract-signed" "signed"

echo "[4/4] summary"
attrib -R "$(W "$OUT/src/data/zero.dat")" >/dev/null 2>&1
if [ $fails -eq 0 ]; then
    echo "all checks passed"
    exit 0
fi
echo "$fails check(s) failed"
exit 1
