#!/usr/bin/env python3
"""Print the archive table of an FPK1 self-extracting package (diagnostics only)."""
import struct
import sys

# Archive entry names may be non-ASCII even on an English-locale CI runner, where sys.stdout
# defaults to cp1252 and would raise UnicodeEncodeError while printing them.
if hasattr(sys.stdout, 'reconfigure'):
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')

FOOTER = struct.Struct('<IHHQQII')     # 32
ARCH = struct.Struct('<IHHIIIQQQQQII')  # 68
META = struct.Struct('<BBHIQQQQII')    # 48
SOLID = struct.Struct('<IBBH5s3sQQII')  # 40
CONFIG = struct.Struct('<IIIIIII')     # 28

# ConfigHead::flags, see src/format.h. "keep" is the negative overwrite bit: clear means replace.
CONFIG_FLAGS = [
    (0x0001, 'run-after'),
    (0x0002, 'keep-existing'),
    (0x0004, 'hide-files'),
    (0x0008, 'hide-dir'),
    (0x0010, 'delete-after-run'),
    (0x0020, 'silent'),
    (0x0040, 'desktop-shortcut'),
    (0x0080, 'start-menu-shortcut'),
]

# The two high bits of the same word say which Windows the package targets; both clear is the
# ordinary 64-bit package, and both set is a corrupt header the stub refuses.
ARCH_BITS = {0x0000: 'x64-only', 0x0100: 'x86-only', 0x0200: 'dual', 0x0300: 'INVALID'}

MACHINES = {0x014c: 'i386 (PE32)', 0x8664: 'x86-64 (PE32+)', 0x0200: 'ia64', 0xaa64: 'arm64'}


def pe_machine(data):
    """The COFF machine field of the file itself, i.e. what Windows reads before it runs anything."""
    if data[:2] != b'MZ':
        return 'not a PE image'
    off = struct.unpack('<I', data[0x3c:0x40])[0]
    if data[off:off + 4] != b'PE\0\0':
        return 'no PE signature'
    m = struct.unpack('<H', data[off + 4:off + 6])[0]
    return f'0x{m:04x} {MACHINES.get(m, "unknown")}'


def dump_config(data, aoff):
    """Print ConfigHead plus the UTF-8 strings that follow it."""
    p = aoff + ARCH.size
    tlen, rlen, alen, nlen, cflags, nelen, r64len = CONFIG.unpack(data[p:p + CONFIG.size])
    p += CONFIG.size
    names = [n for bit, n in CONFIG_FLAGS if cflags & bit]
    # The overwrite bit is negative, so spell out which way the package actually behaves.
    verdict = 'keep files that already exist' if cflags & 0x0002 else 'overwrite existing files'
    arch = ARCH_BITS.get(cflags & 0x0300, 'INVALID')
    print(f'  config arch={arch} flags=0x{cflags:04X} '
          f'({", ".join(names) if names else "none"}) -> {verdict}')
    for label, ln in (('target', tlen), ('run', rlen), ('args', alen), ('name', nlen),
                      ('name_en', nelen), ('run64', r64len)):
        text = data[p:p + ln].decode('utf-8', 'replace')
        p += ln
        print(f'  config {label}={text!r}' if text else f'  config {label}=(empty)')


def main(path):
    with open(path, 'rb') as f:
        data = f.read()
    foot = FOOTER.unpack(data[-FOOTER.size:])
    magic, ver, _fl, aoff, asize, acrc, _r = foot
    assert magic == 0x31584646, 'footer magic mismatch'
    h = ARCH.unpack(data[aoff:aoff + ARCH.size])
    (amagic, aver, hsize, flags, fcount, dcount, moff, msize, doff,
     uncomp, comp, csize, hcrc) = h
    print(f'file={path}')
    print(f'  pe={pe_machine(data)}')
    print(f'  version={aver} flags=0x{flags:X} files={fcount} dirs={dcount} '
          f'archive={asize} uncomp={uncomp} comp={comp}')
    print(f'  data_offset={doff} data_size={moff - doff} meta_size={msize}')
    dump_config(data, aoff)
    if flags & 2:
        sh = SOLID.unpack(data[aoff + doff:aoff + doff + SOLID.size])
        print(f'  SolidHead codec={sh[1]} uncomp={sh[6]} comp={sh[7]}')
    p = aoff + moff
    total_comp = 0
    for _ in range(fcount + dcount):
        me = META.unpack(data[p:p + META.size])
        p += META.size
        typ, eflags, nlen, attrs, mtime, off, esz, usz, crc, _res = me
        name = data[p:p + nlen].decode('utf-8', 'replace')
        p += nlen
        if typ == 1:
            continue
        total_comp += esz
        ratio = (esz / usz * 100) if usz else 0.0
        print(f'  {eflags:02X} off={off:>8} comp={esz:>8} raw={usz:>8} '
              f'{ratio:6.1f}%  {name}')
    print(f'  entries_comp_sum={total_comp}')


if __name__ == '__main__':
    for a in sys.argv[1:]:
        main(a)
