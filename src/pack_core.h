#pragma once

#include "common.h"
#include "codec.h"
#include <atomic>

namespace fpk {

struct FolderStats {
    int files = 0;
    int dirs = 0;
    int skipped = 0;
    int junk = 0;                 // Thumbs.db & co. left out of the count on purpose
    uint64_t bytes = 0;
    std::wstring suggested_exe; // relative path, may be empty
};

// Quick recursive scan used by the builder UI. Reparse points (symlinks/junctions) are skipped.
bool ScanFolder(const std::wstring& folder, FolderStats& out, std::wstring& errorDetail);

enum class PackError {
    None = 0,
    NoStub,
    StubArchMismatch,
    SourceMissing,
    SourceEmpty,
    OutputInSource,
    InvalidRun,
    InvalidIcon,
    InvalidVersion,
    OutputCreate,
    InputOpen,
    ReadFailed,
    WriteFailed,
    CompressFailed,
    ResourcePatch,
    RenameFailed,
    Canceled,
    Other
};

// Bitness of the extractor that is welded to the front of the package. The archive itself is
// architecture-neutral — the same compressed bytes are readable by either build — so this is
// purely "which Windows can open the finished EXE".
//
//   X64   the extractor is 64-bit; the package opens on 64-bit Windows only.
//   X86   the extractor is 32-bit; it opens natively on 32-bit Windows and under WOW64 on 64-bit
//         ones, and the 32-bit view of %ProgramFiles% applies (Program Files (x86)).
//   Dual  the extractor is 32-bit (so it opens everywhere) and the package carries two launchers:
//         run_path on 32-bit systems, run_path_x64 on 64-bit ones. The 32-bit stub turns WOW64
//         file-system redirection off, so environment variables expand exactly as they would in a
//         64-bit process — otherwise the same package would land in two different folders.
enum class Arch { X64 = 0, X86 = 1, Dual = 2 };

struct PackOptions {
    std::wstring source_dir;
    std::wstring output_file;
    std::wstring target_dir;   // may be empty (runtime: <exe dir>\<package name>) or contain env vars
    std::wstring run_path;     // relative to source root, empty = do not run anything
    std::wstring run_args;
    std::wstring package_name; // used for SFX title and default target folder
    // Shown instead of package_name when the package runs on a system whose UI language is English.
    // Empty means "use package_name there as well", which is what a package with a name that needs
    // no translation wants.
    std::wstring package_name_en;
    // Icon and VERSIONINFO for the finished EXE. Empty means "inherit it from run_path"; a
    // non-empty icon_file may be an .ico or any PE image (.exe/.dll), a version_source must be a PE.
    std::wstring icon_file;
    std::wstring version_source;
    Compression compression = Compression::Standard;

    // See Arch above. The caller passes the matching stub to PackBuild; PackBuild checks that the
    // two agree, so a UI bug can never ship a package that dies with "not a valid Win32 application".
    Arch arch = Arch::X64;
    // Arch::Dual only: the program to launch on 64-bit Windows. Ignored otherwise, where run_path
    // is the only launcher.
    std::wstring run_path_x64;

    // Extraction behaviour. Every field here becomes one bit of ConfigHead::flags and is carried
    // out by the stub on the target machine, so a package can be configured without changing the
    // stub at all. Defaults describe the plain "unpack and run" case.
    bool overwrite = true;          // replace files that already exist at the target
    bool hide_files = false;        // mark every extracted file hidden
    bool hide_dir = false;          // mark the top-level extraction folder hidden
    bool delete_after_run = false;  // remove everything we extracted once the program exits
    bool silent = false;            // no progress window; only speak up when something fails
    bool desktop_shortcut = false;  // put a shortcut to run_path on the desktop
    bool start_menu_shortcut = false;
    // Elevation is not a stub flag: the SFX carries no manifest of its own, so the level is baked
    // into RT_MANIFEST at pack time instead. See ApplyStubResources.
    bool request_admin = false;
};

struct PackProgress {
    int permille = 0;          // 0..1000
    int files_done = 0;
    int files_total = 0;
    uint64_t raw_done = 0;
    uint64_t raw_total = 0;
    std::wstring current_file; // relative path of file being processed
};

// Return false from the callback to request cancellation.
using PackProgressCallback = bool (*)(const PackProgress& p, void* user);

struct PackResult {
    PackError error = PackError::None;
    std::wstring detail;       // path or system error description
    uint64_t output_size = 0;
    uint64_t archive_size = 0;
    uint64_t total_raw = 0;
    uint64_t total_comp = 0;
    int file_count = 0;
    int dir_count = 0;
    int skipped = 0;
    int junk = 0;              // files left out because they describe the folder, not its contents
    double seconds = 0.0;

    bool ok() const { return error == PackError::None; }
    bool canceled() const { return error == PackError::Canceled; }
};

// Build a self-extracting single file: stub bytes + compressed archive + footer.
// The output is written to a temporary file first and atomically renamed on success.
PackResult PackBuild(const PackOptions& opt,
                     const void* stub_data, size_t stub_size,
                     PackProgressCallback cb, void* user);

// Checks that a file picked in the UI can really supply an icon (want_icon = true) or a
// VERSIONINFO block, so a wrong choice is reported immediately instead of at the end of a long
// build. errorDetail receives a human readable reason on failure.
bool ProbeResourceSource(const std::wstring& path, bool want_icon, std::wstring& errorDetail);

} // namespace fpk
