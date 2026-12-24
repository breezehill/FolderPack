// Chunked x86 BCJ round-trip check: encode a file in fixed chunks, decode it again in chunks of a
// possibly different size, and verify the bytes come back unchanged. This exercises exactly the
// carry logic the packer and the extractor use, without involving LZMA at all.
//
// usage: bcj_roundtrip <file> [encChunk] [decChunk]
#include "../src/codec.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace fpk;

int main(int argc, char** argv) {
    if (argc < 2) {
        printf("usage: bcj_roundtrip <file> [encChunk] [decChunk]\n");
        return 2;
    }
    const size_t encChunk = argc > 2 ? (size_t)atoi(argv[2]) : 65536;
    const size_t decChunk = argc > 3 ? (size_t)atoi(argv[3]) : 65536;

    FILE* f = fopen(argv[1], "rb");
    if (!f) {
        printf("cannot open %s\n", argv[1]);
        return 2;
    }
    std::vector<uint8_t> raw;
    uint8_t tmp[65536];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), f)) > 0) raw.insert(raw.end(), tmp, tmp + n);
    fclose(f);
    printf("input %zu bytes, encChunk=%zu decChunk=%zu\n", raw.size(), encChunk, decChunk);

    // --- encode
    std::vector<uint8_t> filtered;
    BcjFilter enc;
    enc.Init(true);
    std::vector<uint8_t> buf(encChunk + 64);
    size_t carry = 0, pos = 0;
    while (pos < raw.size()) {
        size_t got = raw.size() - pos < encChunk ? raw.size() - pos : encChunk;
        memcpy(buf.data() + carry, raw.data() + pos, got);
        pos += got;
        const size_t total = carry + got;
        const size_t done = enc.Convert(buf.data(), total);
        filtered.insert(filtered.end(), buf.data(), buf.data() + done);
        if (done < total) memmove(buf.data(), buf.data() + done, total - done);
        carry = total - done;
    }
    if (carry) filtered.insert(filtered.end(), buf.data(), buf.data() + carry);

    // --- decode
    std::vector<uint8_t> restored;
    BcjFilter dec;
    dec.Init(false);
    std::vector<uint8_t> dbuf(decChunk + 64);
    carry = 0;
    pos = 0;
    while (pos < filtered.size()) {
        size_t got = filtered.size() - pos < decChunk ? filtered.size() - pos : decChunk;
        memcpy(dbuf.data() + carry, filtered.data() + pos, got);
        pos += got;
        const size_t total = carry + got;
        const size_t done = dec.Convert(dbuf.data(), total);
        restored.insert(restored.end(), dbuf.data(), dbuf.data() + done);
        if (done < total) memmove(dbuf.data(), dbuf.data() + done, total - done);
        carry = total - done;
    }
    if (carry) restored.insert(restored.end(), dbuf.data(), dbuf.data() + carry);

    if (restored.size() != raw.size()) {
        printf("FAIL size %zu != %zu\n", restored.size(), raw.size());
        return 1;
    }
    for (size_t i = 0; i < raw.size(); ++i) {
        if (restored[i] != raw[i]) {
            printf("FAIL first difference at %zu (0x%02X != 0x%02X)\n", i, restored[i], raw[i]);
            return 1;
        }
    }
    printf("OK round trip identical\n");
    return 0;
}
