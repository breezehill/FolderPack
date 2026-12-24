"""Parse an FPK1 self-extracting package and report each entry.

Used only while developing the packer: it lets us check an entry's codec, offsets and
CRC from outside, and (for LZMA entries) confirm that Python's liblzma can decode the
raw stream the 7-Zip SDK produced.

usage: python dump_archive.py <package.exe> [entry-index]
"""

import lzma
import struct
import sys
import zlib

FOOTER = struct.Struct("<IHHQQII")          # 32 bytes
HEADER = struct.Struct("<IHHIIIQQQQQII")    # 68 bytes
META = struct.Struct("<BBHIQQQQII")         # 48 bytes


def parse(path):
    data = open(path, "rb").read()
    f = FOOTER.unpack_from(data, len(data) - FOOTER.size)
    magic, version, _flags, archive_off, archive_size, _acrc, _res = f
    assert magic == 0x31584646, "bad footer magic"
    h = HEADER.unpack_from(data, archive_off)
    (hmagic, hversion, hsize, hflags, files, dirs, meta_off, meta_size,
     data_off, total_raw, total_comp, cfg_size, hcrc) = h
    assert hmagic == 0x314B5046, "bad header magic"
    meta_start = archive_off + meta_off
    entries = []
    p = meta_start
    for _ in range(files + dirs):
        (etype, eflags, name_len, _attrs, _mtime, off, comp, uncomp, crc, _r) = META.unpack_from(data, p)
        p += META.size
        name = data[p:p + name_len].decode("utf-8", "replace")
        p += name_len
        entries.append(dict(type=etype, flags=eflags, name=name, off=off,
                            comp=comp, uncomp=uncomp, crc=crc))
    return data, archive_off, dict(version=hversion, flags=hflags, data_off=data_off,
                                   total_raw=total_raw, total_comp=total_comp,
                                   meta_off=meta_off, meta_size=meta_size), entries


def decode_lzma(blob, uncomp, bcj=False):
    props = blob[:5]
    prop0 = props[0]
    lc = prop0 % 9
    prop0 //= 9
    lp = prop0 % 5
    pb = prop0 // 5
    dict_size = int.from_bytes(props[1:5], "little")
    filters = []
    if bcj:
        filters.append({"id": lzma.FILTER_X86})
    filters.append({"id": lzma.FILTER_LZMA1, "dict_size": dict_size, "lc": lc, "lp": lp, "pb": pb})
    dec = lzma.LZMADecompressor(format=lzma.FORMAT_RAW, filters=filters)
    out = dec.decompress(blob[5:], max_length=uncomp)
    return out, (lc, lp, pb, dict_size), dec.eof


def main():
    path = sys.argv[1]
    want = int(sys.argv[2]) if len(sys.argv) > 2 else None
    data, archive_off, info, entries = parse(path)
    print("archive_off=%d %s" % (archive_off, info))
    for i, e in enumerate(entries):
        tag = "DIR " if e["type"] == 1 else "FILE"
        print("%s[%d] flags=%d comp=%d uncomp=%d crc=%08X off=%d %s"
              % (tag, i, e["flags"], e["comp"], e["uncomp"], e["crc"], e["off"], e["name"]))
        if e["type"] != 0 or want is None or i != want:
            continue
        blob = data[archive_off + e["off"]: archive_off + e["off"] + e["comp"]]
        print("   head:", blob[:16].hex(" "))
        if e["flags"] in (2, 3):
            try:
                out, params, eof = decode_lzma(blob, e["uncomp"], e["flags"] == 3)
                print("   lzma lc=%d lp=%d pb=%d dict=%d -> %d bytes eof=%s crc=%08X"
                      % (params[0], params[1], params[2], params[3], len(out), eof, zlib.crc32(out)))
            except Exception as exc:  # noqa: BLE001 - diagnostic only
                print("   lzma decode failed:", exc)


if __name__ == "__main__":
    main()
