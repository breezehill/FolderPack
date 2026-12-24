#!/usr/bin/env python3
"""Append a placeholder Authenticode certificate table to a package.

This does NOT sign anything — it only produces the byte layout signtool would produce, so the
"footer is not the last thing in the file any more" case can be regression tested without a
code-signing certificate:

    python tools/fake_sign.py in.exe out.exe
    out.exe /no-run          # must still extract normally

What it does:
  1. read e_lfanew, the optional header magic, and the base of the data directories;
  2. append a WIN_CERTIFICATE blob (PKCS#7 replaced by filler bytes) at the end of the file;
  3. point DataDirectory[4] (the certificate table) at that blob.

A real signature additionally updates the PE checksum and the header hash, neither of which the
stub looks at, so the extraction path is identical.
"""
import struct
import sys


def pe_dirs(buf):
    if buf[:2] != b"MZ":
        raise SystemExit("not a PE file")
    lfanew = struct.unpack_from("<I", buf, 0x3C)[0]
    if buf[lfanew:lfanew + 4] != b"PE\0\0":
        raise SystemExit("no PE signature")
    opt = lfanew + 24
    magic = struct.unpack_from("<H", buf, opt)[0]
    if magic == 0x20B:
        dirs = opt + 112
    elif magic == 0x10B:
        dirs = opt + 96
    else:
        raise SystemExit("unknown optional header magic 0x%x" % magic)
    return dirs


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    src, dst = sys.argv[1], sys.argv[2]
    buf = bytearray(open(src, "rb").read())
    dirs = pe_dirs(buf)

    payload = bytes(range(256)) * 16  # 4 KiB of filler standing in for the PKCS#7 blob
    blob = struct.pack("<IHH", 8 + len(payload), 0x0200, 0x0002) + payload
    blob += b"\0" * ((8 - len(blob) % 8) % 8)  # WIN_CERTIFICATE is 8-byte aligned

    cert_offset = len(buf)
    struct.pack_into("<II", buf, dirs + 4 * 8, cert_offset, len(blob))
    buf += blob
    open(dst, "wb").write(buf)
    print("cert table at %d, %d bytes, file now %d bytes" % (cert_offset, len(blob), len(buf)))


if __name__ == "__main__":
    main()
