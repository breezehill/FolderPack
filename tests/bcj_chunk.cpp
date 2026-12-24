// Compares a one-shot x86 BCJ conversion with the chunked, carry-over conversion the packer and
// the extractor use. If the two disagree the chunk boundary logic is wrong; the differences are
// printed with a little context so the offending instruction is obvious.
//
// usage: bcj_chunk <file> [chunk]
#include "../src/codec.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace fpk;

static std::vector<uint8_t> Slurp(const char* path) {
    std::vector<uint8_t> v;
    FILE* f = fopen(path, "rb");
    if (!f) return v;
    uint8_t tmp[65536];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), f)) > 0) v.insert(v.end(), tmp, tmp + n);
    fclose(f);
    return v;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        printf("usage: bcj_chunk <file> [chunk]\n");
        return 2;
    }
    const size_t chunk = argc > 2 ? (size_t)atoi(argv[2]) : 65536;
    std::vector<uint8_t> raw = Slurp(argv[1]);
    if (raw.empty()) {
        printf("cannot read %s\n", argv[1]);
        return 2;
    }
    printf("input %zu bytes, chunk=%zu\n", raw.size(), chunk);

    // --- one shot
    std::vector<uint8_t> whole = raw;
    {
        BcjFilter f;
        f.Init(true);
        f.Convert(whole.data(), whole.size());
    }

    // --- chunked with carry
    std::vector<uint8_t> part;
    {
        BcjFilter f;
        f.Init(true);
        std::vector<uint8_t> buf(chunk + 64);
        size_t carry = 0, pos = 0;
        while (pos < raw.size()) {
            size_t got = raw.size() - pos < chunk ? raw.size() - pos : chunk;
            memcpy(buf.data() + carry, raw.data() + pos, got);
            pos += got;
            const size_t total = carry + got;
            const size_t done = f.Convert(buf.data(), total);
            part.insert(part.end(), buf.data(), buf.data() + done);
            if (done < total) memmove(buf.data(), buf.data() + done, total - done);
            carry = total - done;
        }
        if (carry) part.insert(part.end(), buf.data(), buf.data() + carry);
    }

    if (argc > 3) {
        FILE* f = fopen(argv[3], "wb");
        if (f) {
            fwrite(part.data(), 1, part.size(), f);
            fclose(f);
            printf("wrote %s\n", argv[3]);
        }
    }

    if (part.size() != whole.size()) {
        printf("FAIL size %zu != %zu\n", part.size(), whole.size());
        return 1;
    }
    size_t diffs = 0;
    for (size_t i = 0; i < whole.size(); ++i) {
        if (part[i] == whole[i]) continue;
        ++diffs;
        if (diffs <= 8) {
            const size_t lo = i > 8 ? i - 8 : 0;
            const size_t hi = i + 8 < whole.size() ? i + 8 : whole.size();
            printf("diff @%zu\n  one-shot:", i);
            for (size_t k = lo; k < hi; ++k) printf(" %02X", whole[k]);
            printf("\n  chunked :");
            for (size_t k = lo; k < hi; ++k) printf(" %02X", part[k]);
            printf("\n");
        }
    }
    printf("%zu differing bytes\n", diffs);
    return diffs == 0 ? 0 : 1;
}
