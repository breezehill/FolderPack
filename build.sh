#!/usr/bin/env bash
# Build FolderPack with w64devkit (https://github.com/skeeto/w64devkit).
# Usage: ./build.sh            (uses D:/w64devkit by default, override with W64DEVKIT=/path)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
DEVKIT="${W64DEVKIT:-D:/w64devkit}"
CXX="$DEVKIT/bin/g++.exe"
CC="$DEVKIT/bin/gcc.exe"
RC="$DEVKIT/bin/windres.exe"
# The same devkit ships a full i686 toolchain, so the 32-bit extractor needs no extra download:
# the stub is the only part of FolderPack that has to exist in both bitnesses, because it is what
# decides which Windows can open a finished package.
CXX32="$DEVKIT/bin/i686-w64-mingw32-g++.exe"
CC32="$DEVKIT/bin/i686-w64-mingw32-gcc.exe"
RC32="$DEVKIT/bin/i686-w64-mingw32-windres.exe"
BUILD="$ROOT/build"

mkdir -p "$BUILD"

# -ffunction-sections/-fdata-sections + --gc-sections: the extractor stub is a fixed-size payload
# that every package carries, so unused code (the deflate *compressor*, the packer, the builder UI)
# must not be dragged into it.
# -DNDEBUG is not a debug/release preference here, it is a shipping requirement: miniz wraps assert()
# in MZ_ASSERT, and a live assert() embeds __FILE__ (the absolute build path on this machine) plus the
# whole assertion text in the binary. That leaks the build directory into a file users hand to other
# people, and the text is dead weight in a stub that every package carries.
CXXFLAGS=(-std=c++17 -O2 -Wall -Wextra -ffunction-sections -fdata-sections -DNDEBUG
          -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX
          -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00
          -DMINIZ_NO_ARCHIVE_APIS -DMINIZ_NO_STDIO -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES
          -I "$ROOT/src" -I "$ROOT/third_party/miniz" -I "$ROOT/third_party/lzma")
MINIZ_FLAGS=(-O2 -ffunction-sections -fdata-sections -DNDEBUG -DMINIZ_NO_ARCHIVE_APIS -DMINIZ_NO_STDIO -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES
             -I "$ROOT/third_party/miniz")
# LZMA SDK is built single threaded (_7ZIP_ST): no worker threads, no extra Win32 plumbing,
# and the encoder still reaches full ratio. Threads.c / LzFindMt.c are therefore not needed.
LZMA_FLAGS=(-O2 -ffunction-sections -fdata-sections -D_7ZIP_ST -I "$ROOT/third_party/lzma")
LDFLAGS=(-static -static-libgcc -static-libstdc++ -mwindows -municode -Wl,--gc-sections -s)
LIBS=(-lgdiplus -lole32 -loleaut32 -luuid -lshlwapi -lcomctl32 -lcomdlg32 -lshell32 -ldwmapi -lgdi32 -luser32)

echo "[1/8] Compression libraries (miniz + LZMA SDK)"
for f in miniz miniz_tdef miniz_tinfl; do
  "$CC" "${MINIZ_FLAGS[@]}" -c "$ROOT/third_party/miniz/$f.c" -o "$BUILD/$f.o"
done
for f in LzmaDec LzmaEnc LzFind Bra86 Alloc; do
  "$CC" "${LZMA_FLAGS[@]}" -c "$ROOT/third_party/lzma/$f.c" -o "$BUILD/$f.o"
done

echo "[2/8] Shared modules"
for f in common ui_util pack_core combo_menu preset; do
  "$CXX" "${CXXFLAGS[@]}" -c "$ROOT/src/$f.cpp" -o "$BUILD/$f.o"
done

echo "[3/8] Extractor stub (SFX, 64-bit)"
"$CXX" "${CXXFLAGS[@]}" -c "$ROOT/src/sfx.cpp" -o "$BUILD/sfx.o"
"$RC" -I "$ROOT/assets" -I "$ROOT/src" -i "$ROOT/src/stub.rc" -o "$BUILD/stub.res" -O coff
# miniz_tdef (the deflate encoder) is only there to satisfy miniz.c's wrapper table; --gc-sections
# drops every byte of it, because the stub only ever decompresses. Its icon is the compact
# assets/stub.ico: the real one is patched in at pack time.
"$CXX" "${LDFLAGS[@]}" -o "$BUILD/stub.exe" \
  "$BUILD/sfx.o" "$BUILD/ui_util.o" "$BUILD/common.o" \
  "$BUILD/miniz.o" "$BUILD/miniz_tinfl.o" "$BUILD/miniz_tdef.o" \
  "$BUILD/LzmaDec.o" "$BUILD/Bra86.o" "$BUILD/Alloc.o" "$BUILD/stub.res" "${LIBS[@]}"

echo "[4/8] Extractor stub (SFX, 32-bit)"
# Same sources, same flags, other compiler. Every object needs a "32" suffix: the two bitnesses
# cannot share a .o, and the 64-bit build is the one the builder ships with by default, so it must
# not be clobbered by the step that produces its fallback twin.
for f in common ui_util; do
  "$CXX32" "${CXXFLAGS[@]}" -c "$ROOT/src/$f.cpp" -o "$BUILD/${f}32.o"
done
for f in miniz miniz_tinfl miniz_tdef; do
  "$CC32" "${MINIZ_FLAGS[@]}" -c "$ROOT/third_party/miniz/$f.c" -o "$BUILD/${f}32.o"
done
for f in LzmaDec Bra86 Alloc; do
  "$CC32" "${LZMA_FLAGS[@]}" -c "$ROOT/third_party/lzma/$f.c" -o "$BUILD/${f}32.o"
done
"$CXX32" "${CXXFLAGS[@]}" -c "$ROOT/src/sfx.cpp" -o "$BUILD/sfx32.o"
# windres shells out to a preprocessor by bare name, so it picks up whatever is first on PATH - and
# only the 64-bit gcc is there. Naming the i686 cpp explicitly is what keeps the .res pe-i386; a
# .res from the 64-bit toolchain is stamped x86-64 and the 32-bit linker refuses it.
"$RC32" --preprocessor="$DEVKIT/bin/i686-w64-mingw32-cpp.exe" \
  -I "$ROOT/assets" -I "$ROOT/src" -i "$ROOT/src/stub.rc" -o "$BUILD/stub32.res" -O coff
"$CXX32" "${LDFLAGS[@]}" -o "$BUILD/stub32.exe" \
  "$BUILD/sfx32.o" "$BUILD/ui_util32.o" "$BUILD/common32.o" \
  "$BUILD/miniz32.o" "$BUILD/miniz_tinfl32.o" "$BUILD/miniz_tdef32.o" \
  "$BUILD/LzmaDec32.o" "$BUILD/Bra8632.o" "$BUILD/Alloc32.o" "$BUILD/stub32.res" "${LIBS[@]}"

echo "[5/8] Builder GUI"
"$CXX" "${CXXFLAGS[@]}" -c "$ROOT/src/builder.cpp" -o "$BUILD/builder.o"
"$RC" -I "$BUILD" -I "$ROOT/assets" -I "$ROOT/src" -i "$ROOT/src/builder.rc" -o "$BUILD/builder.res" -O coff
"$CXX" "${LDFLAGS[@]}" -o "$ROOT/FolderPack.exe" \
  "$BUILD/builder.o" "$BUILD/combo_menu.o" "$BUILD/preset.o" "$BUILD/pack_core.o" "$BUILD/ui_util.o" "$BUILD/common.o" \
  "$BUILD/miniz.o" "$BUILD/miniz_tdef.o" "$BUILD/miniz_tinfl.o" \
  "$BUILD/LzmaEnc.o" "$BUILD/LzmaDec.o" "$BUILD/LzFind.o" "$BUILD/Bra86.o" "$BUILD/Alloc.o" \
  "$BUILD/builder.res" "${LIBS[@]}"

echo "[6/8] Command line packer and test probes"
"$CXX" "${CXXFLAGS[@]}" -c "$ROOT/tests/pack_cli.cpp" -o "$BUILD/pack_cli.o"
"$CXX" -static -static-libgcc -static-libstdc++ -municode -Wl,--gc-sections -s -o "$BUILD/pack_cli.exe" \
  "$BUILD/pack_cli.o" "$BUILD/pack_core.o" "$BUILD/common.o" \
  "$BUILD/miniz.o" "$BUILD/miniz_tdef.o" "$BUILD/miniz_tinfl.o" \
  "$BUILD/LzmaEnc.o" "$BUILD/LzmaDec.o" "$BUILD/LzFind.o" "$BUILD/Bra86.o" "$BUILD/Alloc.o" \
  -lshell32 -lole32 -loleaut32 -luuid -lshlwapi
# The settings probe is a test binary, but it links the same preset.o the builder uses: that is the
# only way to call the reader the way the window calls it, code page fallback and all.
"$CXX" "${CXXFLAGS[@]}" -c "$ROOT/tests/settings_probe.cpp" -o "$BUILD/settings_probe.o"
"$CXX" -static -static-libgcc -static-libstdc++ -municode -Wl,--gc-sections -s -o "$BUILD/settings_probe.exe" \
  "$BUILD/settings_probe.o" "$BUILD/preset.o" "$BUILD/common.o" \
  -lshell32 -lole32 -loleaut32 -luuid -lshlwapi

echo "[7/8] Regression sample application"
# tests/sample/bin/hello.exe is the launch target the regression run packs. It is built here instead
# of being committed: it carries a real icon and a full VERSIONINFO (2,5,1,0), which is exactly what
# proves that a package inherits both from the program the user picks in the builder. Keeping the
# binary out of the tree means a clean clone has no executables in it at all.
# The empty directory is recreated for the same reason git cannot carry it: without it a fresh clone
# silently loses the "empty directory created" check in regress.sh.
mkdir -p "$ROOT/tests/sample/bin" "$ROOT/tests/sample/data/empty_dir"
"$CXX" "${CXXFLAGS[@]}" -c "$ROOT/tests/sample_app.cpp" -o "$BUILD/sample_app.o"
"$RC" -I "$ROOT/assets" -I "$ROOT/tests" -i "$ROOT/tests/sample_app.rc" -o "$BUILD/sample_app.res" -O coff
"$CXX" "${LDFLAGS[@]}" -o "$ROOT/tests/sample/bin/hello.exe" \
  "$BUILD/sample_app.o" "$BUILD/sample_app.res"

echo "[8/8] Done"
ls -la "$ROOT/FolderPack.exe" "$BUILD/stub.exe" "$BUILD/stub32.exe" "$BUILD/pack_cli.exe" "$BUILD/settings_probe.exe" "$ROOT/tests/sample/bin/hello.exe"
