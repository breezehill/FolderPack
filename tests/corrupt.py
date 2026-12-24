#!/usr/bin/env python3
"""Damage exactly one field of an FPK1 package, to prove the extractor notices.

Usage: corrupt.py <in.exe> <out.exe> <what>

  footer-crc   flip one bit of Footer::archive_crc. Nothing else changes, so this is the case where
               the archive is structurally perfect and only the checksum disagrees.
  meta-size    enlarge ArchiveHeader::meta_size by 4 KB. That field is covered by header_crc, so the
               header check has to catch it before anything is read out of the table.
  solid-comp   enlarge SolidHead::comp_size by 4 KB. Deliberately outside both checksums: neither
               header_crc nor archive_crc covers the data area, so only the reader's own bounds and
               the decoder can notice this one.

The three are the difference between "the checksum works" and "the reader survives garbage", which
is why they are separate cases rather than one.
"""
import struct
import sys

FOOTER = struct.Struct('<IHHQQII')      # 32 bytes, last thing in the file
ARCH = struct.Struct('<IHHIIIQQQQQII')  # 68 bytes, at Footer::archive_offset
SOLID = struct.Struct('<IBBH5s3sQQII')  # 40 bytes, at ArchiveHeader::data_offset


def main(src, dst, what):
    with open(src, 'rb') as f:
        data = bytearray(f.read())

    foot_at = len(data) - FOOTER.size
    magic, _ver, _fl, aoff, _asize, _acrc, _r = FOOTER.unpack_from(data, foot_at)
    if magic != 0x31584646:
        sys.exit('corrupt.py: not an FPK1 package (footer magic mismatch)')
    if what == 'footer-crc':
        # Footer::archive_crc sits at +24: magic, version, flags, archive_offset, archive_size.
        at = foot_at + 24
        data[at] ^= 0x01
        print(f'  footer archive_crc bit 0 flipped at 0x{at:X}')
    elif what == 'meta-size':
        at = aoff + 28  # magic, version, header_size, flags, file_count, dir_count, meta_offset
        size = struct.unpack_from('<Q', data, at)[0]
        struct.pack_into('<Q', data, at, size + 4096)
        print(f'  meta_size {size} -> {size + 4096} at 0x{at:X}')
    elif what == 'solid-comp':
        doff = ARCH.unpack_from(data, aoff)[8]  # ArchiveHeader::data_offset
        at = aoff + doff + 24  # SolidHead::comp_size
        size = struct.unpack_from('<Q', data, at)[0]
        struct.pack_into('<Q', data, at, size + 4096)
        print(f'  SolidHead comp_size {size} -> {size + 4096} at 0x{at:X}')
    else:
        sys.exit(f'corrupt.py: unknown damage "{what}"')

    with open(dst, 'wb') as f:
        f.write(data)


if __name__ == '__main__':
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2], sys.argv[3])
