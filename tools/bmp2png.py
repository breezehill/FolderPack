#!/usr/bin/env python3
"""Convert a 24/32-bit BMP to PNG without any third-party dependency.

Used for reviewing UI screenshots: System.Drawing is blocked by policy in this
environment, and most viewers cannot open the raw PrintWindow output.
"""
import struct
import sys
import zlib


def read_bmp(path):
    data = open(path, "rb").read()
    offset = struct.unpack_from("<I", data, 10)[0]
    width, height = struct.unpack_from("<ii", data, 18)
    bpp = struct.unpack_from("<H", data, 28)[0]
    compression = struct.unpack_from("<I", data, 30)[0]
    if compression not in (0, 3):
        raise SystemExit("unsupported BMP compression: %d" % compression)
    if bpp not in (24, 32):
        raise SystemExit("unsupported BMP bit depth: %d" % bpp)
    top_down = height < 0
    height = abs(height)
    stride = ((width * bpp // 8) + 3) // 4 * 4
    step = bpp // 8
    rows = []
    for y in range(height):
        src = y if top_down else height - 1 - y
        line = data[offset + src * stride: offset + src * stride + width * step]
        row = bytearray(b"\x00")
        for x in range(width):
            b, g, r = line[x * step], line[x * step + 1], line[x * step + 2]
            row += bytes((r, g, b))
        rows.append(bytes(row))
    return width, height, b"".join(rows)


def write_png(path, width, height, pixels):
    def chunk(tag, payload):
        body = tag + payload
        return struct.pack(">I", len(payload)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
           + chunk(b"IDAT", zlib.compress(pixels, 6)) + chunk(b"IEND", b""))
    open(path, "wb").write(png)


def main(argv):
    if len(argv) < 3:
        print("usage: bmp2png.py in.bmp out.png [in2.bmp out2.png ...]")
        return 2
    args = argv[1:]
    for i in range(0, len(args), 2):
        width, height, pixels = read_bmp(args[i])
        write_png(args[i + 1], width, height, pixels)
        print("%s -> %s (%dx%d)" % (args[i], args[i + 1], width, height))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
