#pragma once

// Compression layer shared by the packer (encoder) and the self-extracting stub (decoder).
//
// Two codecs are stored per file, chosen when the package is built:
//   * raw deflate (miniz)        - the "fast" preset, ~10x faster to build
//   * LZMA (7-Zip SDK)           - the default, noticeably smaller output
//
// LZMA entries can additionally be pre-filtered with the x86 BCJ converter, which turns
// relative call/jump displacements into absolute ones. Executables compress far better that
// way, which is exactly what 7-Zip / NSIS / Inno Setup do for PE images.

#include <cstddef>
#include <cstdint>
#include <cwctype>
#include <string>

#include "Bra.h"

namespace fpk {

enum class Compression : uint8_t {
    Fast = 0,     // raw deflate, quickest build, largest package
    Standard = 1, // LZMA, default
    Maximum = 2,  // LZMA with a larger dictionary and a deeper search
};

// Per-file codec ids live in format.h (kEntryStored / kEntryDeflate / kEntryLzma /
// kEntryLzmaBcj), because they are part of the on-disk layout.

constexpr size_t kLzmaPropsSize = 5;

struct LzmaPreset {
    uint32_t dict;       // dictionary size cap, clamped down to the file size
    uint32_t fast_bytes; // match finder "nice length"
};

inline LzmaPreset LzmaPresetFor(Compression level) {
    switch (level) {
    case Compression::Maximum: return { 32u << 20, 273 };
    case Compression::Fast:    return { 4u << 20, 32 };
    default:                   return { 16u << 20, 64 };
    }
}

// Round up to a power of two, clamped to [64 KiB, cap]. Keeps tiny files from reserving a
// 16 MB dictionary in both the packer and the extractor.
inline uint32_t LzmaDictFor(uint64_t fileSize, uint32_t cap) {
    uint32_t v = 64u << 10;
    while (v < cap && (uint64_t)v < fileSize) v <<= 1;
    if (v > cap) v = cap;
    return v;
}

// PE images are the only files where the BCJ filter pays off.
inline bool IsPeCodecName(const std::wstring& path) {
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    size_t sep = path.find_last_of(L"\\/");
    if (sep != std::wstring::npos && dot < sep) return false; // dot belongs to a folder name
    std::wstring ext = path.substr(dot);
    for (auto& c : ext) c = (wchar_t)towlower(c);
    static const wchar_t* kExts[] = { L".exe", L".dll", L".sys", L".ocx", L".cpl", L".scr", L".drv", L".efi" };
    for (auto e : kExts) {
        if (ext == e) return true;
    }
    return false;
}

// Streamed x86 BCJ converter. x86_Convert() rewrites every displacement it can prove is a
// call/jump target and leaves a short tail untouched, because the next bytes are needed to
// decide. The caller therefore feeds the unconverted tail back in front of the next chunk and
// emits whatever is left at end of stream as-is. The filter is a bijection over arbitrary
// bytes, so the same code is used for encoding and decoding.
class BcjFilter {
public:
    void Init(bool encoding) {
        encoding_ = encoding ? 1 : 0;
        ip_ = 0;
        state_ = 0;
    }

    // Converts the convertible prefix of data[0..n). Returns the number of bytes that are now
    // final; data[done..n) is still raw and must be carried over.
    size_t Convert(uint8_t* data, size_t n) {
        size_t done = x86_Convert((Byte*)data, (SizeT)n, ip_, &state_, encoding_);
        ip_ += (uint32_t)done;
        return done;
    }

private:
    uint32_t ip_ = 0;
    uint32_t state_ = 0;
    int encoding_ = 1;
};

} // namespace fpk
