#pragma once

#include <cstdint>

// FolderPack single-file archive format ("FPK1").
//
// Layout of a self-extracting package:
//   [ SFX stub PE executable            ]  <- 64-bit or 32-bit build, see kConfigArchMask below
//   [ ArchiveHeader (fpk::ArchiveHeader) ]  <- archive_offset
//   [ ConfigHead + UTF-8 config strings  ]
//   [ File data: raw deflate / LZMA streams, or stored bytes ]
//        - or, for a solid archive, one SolidHead + a single shared stream + the bytes of files
//          that were already compressed and are therefore stored verbatim
//   [ Metadata table (fpk::MetaEntry...) ]  <- meta_offset
//   [ Footer (fpk::Footer)               ]  <- end of file
//
// All offsets stored inside the archive are relative to archive_offset.
// Strings are UTF-8 on disk and converted to UTF-16 (wide) at runtime.

namespace fpk {

constexpr uint32_t kArchiveMagic = 0x314B5046u; // bytes "FPK1"
constexpr uint32_t kFooterMagic  = 0x31584646u; // bytes "FFX1"
// 2 = per-entry LZMA codecs, 3 = optional single solid stream, 4 = architecture of the package and
// the second launcher a dual-arch one carries. A stub refuses anything it was not built for, so
// bumping the version keeps an old extractor from mis-reading a newer package.
constexpr uint16_t kFormatVersion = 4;

constexpr uint8_t kEntryFile = 0;
constexpr uint8_t kEntryDir  = 1;

// Entry codecs (MetaEntry::flags). LZMA entries start with their 5 property bytes, which are
// counted in comp_size; the BCJ variant additionally has the x86 branch filter applied.
constexpr uint8_t kEntryStored  = 0;
constexpr uint8_t kEntryDeflate = 1;
constexpr uint8_t kEntryLzma    = 2;
constexpr uint8_t kEntryLzmaBcj = 3;

// In a solid archive (kArchiveSolid) MetaEntry::flags carries at most two bits:
//   kEntryBcj       the file was passed through the x86 BCJ converter before being appended to
//                   the shared stream (MetaEntry::offset is then its position in that stream)
//   kEntrySolidRaw  the file is *not* part of the stream at all. Already-compressed data (JPEG,
//                   MP4, ZIP, ...) only grows under LZMA, so it is kept verbatim in a region that
//                   follows the stream (MetaEntry::offset is then its position in that region).
constexpr uint8_t kEntryBcj      = 0x80;
constexpr uint8_t kEntrySolidRaw = 0x40;

// ConfigHead::flags. Each bit is one behaviour the builder can switch on; a stub that does not
// know a bit simply ignores it, so adding options never needs a format version bump.
//
// The overwrite bit is deliberately negative ("keep what is already there"). Packages written
// before this bit existed carried flags 0x0000 or kConfigRunAfter only, and they always replaced
// existing files. A positive bit would make every one of them silently start skipping files, so
// the default (bit clear) has to mean overwrite.
constexpr uint32_t kConfigRunAfter        = 0x00000001u;
constexpr uint32_t kConfigKeepExisting    = 0x00000002u; // leave files that already exist alone
constexpr uint32_t kConfigHideFiles       = 0x00000004u;
constexpr uint32_t kConfigHideDir         = 0x00000008u;
constexpr uint32_t kConfigDeleteAfterRun  = 0x00000010u; // remove what we extracted once the program exits
constexpr uint32_t kConfigSilent          = 0x00000020u; // no window unless something goes wrong
constexpr uint32_t kConfigDesktopShortcut = 0x00000040u;
constexpr uint32_t kConfigStartMenuShortcut = 0x00000080u;

// ConfigHead::flags, architecture bits. These describe the *stub* welded to the front of the
// package, not the archive: the data area is the same bytes whichever build of the extractor reads
// it. Two bits, one of three values, and the default (both clear) is the plain 64-bit package
// FolderPack has always produced — so a package written before this field existed needs no special
// case anywhere.
constexpr uint32_t kConfigArchMask = 0x00000300u;
constexpr uint32_t kConfigArchX86  = 0x00000100u; // 32-bit stub, single launcher
constexpr uint32_t kConfigArchDual = 0x00000200u; // 32-bit stub, launcher chosen by the OS bitness

// ArchiveHeader::flags
constexpr uint32_t kArchiveLzma  = 0x00000001u; // at least one entry is LZMA-compressed
constexpr uint32_t kArchiveSolid = 0x00000002u; // data area is a single shared stream

// SolidHead::codec
constexpr uint8_t kSolidLzma   = 0;
constexpr uint8_t kSolidStored = 1;
constexpr uint32_t kSolidMagic = 0x31445346u;   // bytes "FSD1"

#pragma pack(push, 1)

struct ArchiveHeader {
    uint32_t magic;
    uint16_t version;
    uint16_t header_size;
    uint32_t flags;
    uint32_t file_count;
    uint32_t dir_count;
    uint64_t meta_offset;         // relative to archive start
    uint64_t meta_size;
    uint64_t data_offset;         // relative to archive start
    uint64_t total_uncompressed;
    uint64_t total_compressed;
    uint32_t config_size;         // bytes following this header
    uint32_t header_crc;          // crc32 of header (this field zeroed) + config bytes
};

struct ConfigHead {
    uint32_t target_len;
    uint32_t run_len;
    uint32_t args_len;
    uint32_t name_len;
    uint32_t flags;
    uint32_t name_en_len;         // optional English display name, 0 when the author left it empty
    uint32_t run64_len;           // dual-arch packages only: the launcher for 64-bit systems, else 0
};

struct MetaEntry {
    uint8_t  type;                // kEntryFile / kEntryDir
    uint8_t  flags;               // kEntryDeflate for files, 0 for stored
    uint16_t name_len;            // UTF-8 byte length of relative path
    uint32_t attributes;          // Win32 file attributes at pack time (restored on extraction)
    uint64_t mtime;               // Windows FILETIME
    uint64_t offset;              // file data offset, relative to archive start
    uint64_t comp_size;
    uint64_t uncomp_size;
    uint32_t crc32;               // crc32 of uncompressed file data
    uint32_t reserved;
};

// Present only in a solid archive: it sits at ArchiveHeader::data_offset and the stream follows
// it. Files are concatenated in the order the metadata table lists them, so MetaEntry::offset is
// an offset into the *uncompressed* concatenation and MetaEntry::comp_size is always 0. Entries
// flagged kEntrySolidRaw are not part of the stream; their bytes sit verbatim between the end of
// the stream and the metadata table, so ArchiveHeader::total_compressed covers both regions.
struct SolidHead {
    uint32_t magic;               // kSolidMagic
    uint8_t  codec;               // kSolidLzma / kSolidStored
    uint8_t  flags;               // reserved
    uint16_t props_size;          // kLzmaPropsSize for kSolidLzma, 0 otherwise
    uint8_t  props[5];            // LZMA properties
    uint8_t  reserved8[3];
    uint64_t uncomp_size;         // plain bytes in the stream only (verbatim region excluded)
    uint64_t comp_size;           // payload bytes following this header
    uint32_t crc32;               // reserved
    uint32_t reserved;
};

struct Footer {
    uint32_t magic;               // kFooterMagic
    uint16_t version;
    uint16_t flags;
    uint64_t archive_offset;      // absolute offset of ArchiveHeader in the EXE
    uint64_t archive_size;        // header + config + data + metadata
    uint32_t archive_crc;         // crc32 of header(with crc) + config + metadata
    uint32_t reserved;
};

#pragma pack(pop)

static_assert(sizeof(ArchiveHeader) == 68, "ArchiveHeader layout changed");
static_assert(sizeof(ConfigHead) == 28, "ConfigHead layout changed");
static_assert(sizeof(MetaEntry) == 48, "MetaEntry layout changed");
static_assert(sizeof(SolidHead) == 40, "SolidHead layout changed");
static_assert(sizeof(Footer) == 32, "Footer layout changed");

} // namespace fpk
