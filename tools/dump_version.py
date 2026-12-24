#!/usr/bin/env python3
"""Dump or compare RT_VERSION (type 16) resource blobs from PE files.

Used to prove that the packager copies the launcher's version block verbatim
instead of regenerating it. No third-party dependencies.
"""
import struct
import sys


def rva_to_off(pe, rva, secs):
    for va, vsize, raw_off, raw_size in secs:
        if va <= rva < va + max(vsize, raw_size):
            return raw_off + (rva - va)
    raise ValueError("RVA 0x%X not mapped" % rva)


def read_pe(path):
    with open(path, "rb") as f:
        data = f.read()
    if data[:2] != b"MZ":
        raise ValueError("not a PE")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off:pe_off + 4] != b"PE\0\0":
        raise ValueError("bad PE signature")
    nsec = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe_off + 20)[0]
    opt = pe_off + 24
    magic = struct.unpack_from("<H", data, opt)[0]
    dd = opt + (112 if magic == 0x20B else 96)
    res_rva = struct.unpack_from("<I", data, dd + 2 * 8)[0]
    secs = []
    sec_off = opt + opt_size
    for i in range(nsec):
        o = sec_off + i * 40
        vsize = struct.unpack_from("<I", data, o + 8)[0]
        va = struct.unpack_from("<I", data, o + 12)[0]
        raw_size = struct.unpack_from("<I", data, o + 16)[0]
        raw_off = struct.unpack_from("<I", data, o + 20)[0]
        secs.append((va, vsize, raw_off, raw_size))
    return data, res_rva, secs


def find_version_blob(path):
    data, res_rva, secs = read_pe(path)
    base = rva_to_off(data, res_rva, secs)

    def walk(off, depth, want_type):
        named = struct.unpack_from("<H", data, off + 12)[0]
        ids = struct.unpack_from("<H", data, off + 14)[0]
        for i in range(named + ids):
            e = off + 16 + i * 8
            name = struct.unpack_from("<I", data, e)[0]
            target = struct.unpack_from("<I", data, e + 4)[0]
            if depth == 0:
                if (name & 0x80000000) == 0 and name == want_type:
                    yield from walk(base + (target & 0x7FFFFFFF), 1, want_type)
            elif depth == 1:
                if (name & 0x80000000) == 0 and name == 1:
                    yield from walk(base + (target & 0x7FFFFFFF), 2, want_type)
            else:
                if target & 0x80000000:
                    continue
                de = base + target
                rva = struct.unpack_from("<I", data, de)[0]
                size = struct.unpack_from("<I", data, de + 4)[0]
                off = rva_to_off(data, rva, secs)
                yield data[off:off + size]

    blobs = list(walk(base, 0, 16))
    return blobs[0] if blobs else None


CONTAINERS = ("VS_VERSION_INFO", "StringFileInfo", "VarFileInfo", "Translation")


def _utf16z(blob, start, limit):
    chars = []
    i = start
    while i + 1 < limit:
        ch = struct.unpack_from("<H", blob, i)[0]
        i += 2
        if ch == 0:
            break
        chars.append(chr(ch))
    return "".join(chars), i


def version_strings(blob, base=0, end=None, depth=0):
    """Recursively walk VS_VERSIONINFO blocks and collect UTF-16 key/value pairs."""
    if end is None:
        end = len(blob)
    out = []
    i = base
    while i + 6 <= end:
        wlen, wvlen, wtype = struct.unpack_from("<HHH", blob, i)
        if wlen < 6 or i + wlen > end:
            break
        key, after_key = _utf16z(blob, i + 6, i + wlen)
        aligned = (after_key + 3) & ~3
        if key == "VS_VERSION_INFO":
            # Skip the fixed-size VS_FIXEDFILEINFO value that sits between the key and children.
            child = aligned + wvlen
            out.extend(version_strings(blob, child, i + wlen, depth + 1))
        elif key in CONTAINERS or wvlen == 0:
            # "040904B0" style StringTable blocks carry no value of their own.
            out.extend(version_strings(blob, aligned, i + wlen, depth + 1))
        elif wtype == 1 and key:
            value, _ = _utf16z(blob, aligned, i + wlen)
            out.append((key, value))
        i += (wlen + 3) & ~3
    return out


def main(argv):
    if len(argv) < 2:
        print("usage: dump_version.py <a.exe> [b.exe]")
        return 2
    a = find_version_blob(argv[1])
    if a is None:
        print("no version resource in %s" % argv[1])
        return 1
    if len(argv) == 2:
        print("blob size: %d" % len(a))
        for k, v in version_strings(a):
            print("  %-20s %r" % (k, v))
        return 0
    b = find_version_blob(argv[2])
    if b is None:
        print("no version resource in %s" % argv[2])
        return 1
    print("A %s: %d bytes" % (argv[1], len(a)))
    print("B %s: %d bytes" % (argv[2], len(b)))
    if a == b:
        print("RESULT: identical")
    else:
        print("RESULT: DIFFERENT")
        for i in range(min(len(a), len(b))):
            if a[i] != b[i]:
                print("  first diff at offset %d" % i)
                break
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
