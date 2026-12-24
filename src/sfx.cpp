// FolderPack self-extracting runtime (SFX stub).
// Appended archive format: see format.h. UI language follows the Windows UI language
// (Chinese -> Simplified Chinese, everything else -> English) and can be overridden
// with /lang=en or /lang=zh. Optional switches: /dir=<path>, /no-run.

#include "common.h"
#include "format.h"
#include "codec.h"
#include "ui_util.h"
#include "miniz.h"
#include "LzmaDec.h"
#include "Alloc.h"

#include <shellapi.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <atomic>
#include <vector>
#include <string>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <algorithm>

using namespace fpk;
using namespace ui;

namespace {

// A small, quiet window with no title bar at all: one header row (icon + name + percentage), one
// thin bar, one status row. Nothing else competes with the progress. Error states are the only
// exception - they need room for a wrapped message, so the window grows.
constexpr int kLogicalW = 400;
constexpr int kNormalH = 104;
constexpr int kTallH = 184;
constexpr float kPad = 22.0f;
constexpr float kIconSize = 18.0f;
constexpr float kBarY = 42.0f;
constexpr float kBarH = 5.0f;
constexpr float kBtnH = 30.0f;
constexpr float kBottomPad = 16.0f;

constexpr UINT WM_APP_PROGRESS = WM_APP + 1;
constexpr UINT WM_APP_DONE = WM_APP + 2;

// Field diagnostics.
//
// A package that works should not pay for its own logging, so nothing is written while it does its
// job: lines go into a small ring buffer in memory, and the buffer is flushed to
// %TEMP%\FolderPack\sfx.log only when something fails. That is exactly the moment the file is worth
// having, and %TEMP% is a place a user can reach without an administrator.
//
// FPK_DEBUG=1 keeps the always-on behaviour (appended next to the package, one file per run) for
// development, where a package that works can still be worth a look.
constexpr size_t kLogKeep = 400;
std::vector<std::string> g_logLines;
std::wstring g_logPath;
SYSTEMTIME g_startTime{};

// Stamped on the first thing worth logging, so a report says when the run began rather than when it
// happened to fail.
void StampStart() {
    if (g_startTime.wYear == 0) GetLocalTime(&g_startTime);
}

bool DebugPassthrough() {
    static const bool on = [] {
        wchar_t v[8] = { 0 };
        return GetEnvironmentVariableW(L"FPK_DEBUG", v, 8) > 0 && v[0] != L'0';
    }();
    return on;
}

// Formatted wide and stored as UTF-8. A narrow vsnprintf would run %ls through the C locale, which
// turns every non-ASCII file name in a Chinese path into "?" - and a log that cannot spell the path
// that failed is worth very little. The log is also the text the Details dialog shows and copies,
// so it has to survive both a paste into a bug report and Notepad on a legacy system.
void DbgLog(const wchar_t* fmt, ...) {
    StampStart();
    wchar_t buf[512];
    va_list ap;
    va_start(ap, fmt);
    const int len = _vsnwprintf(buf, 511, fmt, ap);
    va_end(ap);
    buf[511] = L'\0';
    if (len < 0) buf[0] = L'\0';  // msvcrt reports truncation as -1 instead of the required length
    std::string line = WideToUtf8(buf);
    if (g_logLines.size() >= kLogKeep) g_logLines.erase(g_logLines.begin());
    g_logLines.push_back(line);
    if (!DebugPassthrough()) return;
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    wchar_t* slash = wcsrchr(path, L'\\');
    if (!slash) return;
    lstrcpynW(slash + 1, L"fpk_debug.log", (int)(MAX_PATH - (slash + 1 - path)));
    static bool first = true;
    FILE* f = _wfopen(path, first ? L"wb" : L"ab");
    const bool bom = first;
    first = false;
    if (!f) return;
    if (bom) fwrite("\xEF\xBB\xBF", 1, 3, f);  // so Notepad does not guess the codepage
    fputs(line.c_str(), f);
    fputc('\n', f);
    fclose(f);
}

// Writes the buffered diagnostics to %TEMP%\FolderPack\sfx.log and remembers where they went. Only
// the failure paths call this, and each one overwrites the file: the last failing run is the one
// worth reading.
bool FlushLog() {
    if (g_logLines.empty()) return false;
    wchar_t temp[MAX_PATH];
    const DWORD n = GetTempPathW(MAX_PATH, temp);
    if (n == 0 || n >= MAX_PATH) return false;
    std::wstring dir = temp;
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
    dir += L"\\FolderPack";
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring path = dir + L"\\sfx.log";
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    fwrite("\xEF\xBB\xBF", 1, 3, f);  // the text is UTF-8; the BOM keeps Notepad from guessing
    for (const std::string& line : g_logLines) {
        fputs(line.c_str(), f);
        fputc('\n', f);
    }
    fclose(f);
    g_logPath = path;
    return true;
}

// The path is only known after a failure has flushed the buffer, which is exactly when the Details
// dialog wants to print it. Empty until then.
const std::wstring& LogPath() { return g_logPath; }
constexpr UINT WM_APP_ERROR = WM_APP + 3;
constexpr UINT WM_APP_CANCELED = WM_APP + 4;
constexpr UINT WM_APP_CLEANED = WM_APP + 5;

constexpr UINT_PTR kTimerStart = 1;
constexpr UINT_PTR kTimerClose = 2;

enum class State { Extracting, Done, Launching, Canceled, Error, LaunchError };
enum class BtnKind { Primary, Secondary };
enum class BtnIcon { None, Play, FolderOpen, Refresh, Close, Check };

struct Entry {
    bool is_dir = false;
    uint8_t flags = 0;
    std::wstring rel;
    std::wstring full;
    uint32_t attributes = 0;
    uint64_t mtime = 0;
    uint64_t offset = 0;
    uint64_t comp_size = 0;
    uint64_t uncomp_size = 0;
    uint32_t crc32 = 0;
};

struct ProgressMsg {
    int permille = 0;
    int filesDone = 0;
    int filesTotal = 0;
    uint64_t doneComp = 0;
    uint64_t totalComp = 0;
    std::wstring current;
};

struct TextMsg { std::wstring text; };

struct Archive {
    HANDLE file = INVALID_HANDLE_VALUE;
    std::wstring exeDir;
    uint64_t archiveOffset = 0;
    uint64_t archiveSize = 0;
    uint64_t dataOffsetAbs = 0;
    uint64_t dataAbs = 0;         // absolute offset of the data area
    uint64_t dataSize = 0;        // bytes between data_offset and meta_offset
    bool solid = false;           // data area is one shared stream
    uint64_t rawBaseAbs = 0;      // absolute offset of the verbatim region (solid archives)
    uint64_t rawSize = 0;         // bytes in that region
    uint64_t streamComp = 0;      // compressed bytes of the shared stream itself
    uint64_t metaOffsetRel = 0;
    uint64_t metaSize = 0;
    uint64_t totalRaw = 0;
    uint64_t totalComp = 0;
    std::vector<Entry> entries;
    int fileCount = 0;
    int dirCount = 0;
    std::wstring targetDir;
    std::wstring runPath;
    // Dual-arch packages only: the launcher to use on 64-bit Windows. runPath stays the one for
    // 32-bit Windows, which is also the one this stub runs as, so anything that just needs "a
    // program to start" can keep reading runPath.
    std::wstring runPath64;
    std::wstring runArgs;
    std::wstring packageName;
    std::wstring displayName;     // packageName without the builder's "_单文件" / "_Setup" suffix
    std::wstring displayNameEn;   // optional English name, used for display when lang == En
    bool runAfter = false;
    // Extraction options, straight from ConfigHead::flags. See src/format.h for the encoding.
    bool keepExisting = false;
    bool hideFiles = false;
    bool hideDir = false;
    bool deleteAfterRun = false;
    bool silent = false;
    bool desktopShortcut = false;
    bool startMenuShortcut = false;
};

struct Fonts {
    Font* title = nullptr;
    Font* subtitle = nullptr;
    Font* label = nullptr;
    Font* dest = nullptr;
    Font* name = nullptr;
    Font* percent = nullptr;
    Font* line = nullptr;
    Font* status = nullptr;
    Font* stats = nullptr;
    Font* button = nullptr;
    Font* small = nullptr;
    ~Fonts() { Reset(); }
    void Reset() {
        delete title; delete subtitle; delete label; delete dest; delete name; delete percent;
        delete line; delete status; delete stats; delete button; delete small;
        title = subtitle = label = dest = name = percent = line = status = stats = button = small = nullptr;
    }
    void Create(UiLang lang) {
        Reset();
        title = MakeFont(lang, 16.0f, true);
        subtitle = MakeFont(lang, 11.5f, false);
        label = MakeFont(lang, 10.5f, false);
        dest = MakeFont(lang, 11.5f, false);
        name = MakeFont(lang, 12.5f, true);
        percent = MakeFont(lang, 15.0f, true);
        line = MakeFont(lang, 10.5f, false);
        status = MakeFont(lang, 11.5f, false);
        stats = MakeFont(lang, 11.0f, false);
        button = MakeFont(lang, 12.0f, false);
        small = MakeFont(lang, 10.0f, false);
    }
};

struct Btn {
    int id = 0;
    std::wstring text;
    BtnKind kind = BtnKind::Secondary;
    BtnIcon icon = BtnIcon::None;
    RectF rect;
};

struct SfxApp {
    HWND hwnd = nullptr;
    UiLang lang = UiLang::En;
    Bitmap* appIcon = nullptr;
    std::wstring targetOverride;
    bool noRun = false;
    bool loaded = false;
    Archive ar;
    State state = State::Extracting;
    std::atomic<bool> cancel{ false };
    HANDLE thread = nullptr;
    HANDLE child = nullptr;       // the launched program, kept open when we have to wait for it
    bool closing = false;
    float scale = 1.0f;
    Fonts fonts;

    int permille = 0;
    int filesDone = 0;
    int filesTotal = 0;
    uint64_t doneComp = 0;
    uint64_t totalComp = 0;
    std::wstring currentFile;
    std::wstring errorText;
    int errorH = 0;               // measured height of the failure card (0 = use the default)
    std::wstring launchedDisplay;
    bool waitingExit = false;     // launched program is still running and will be cleaned up after

    std::vector<std::wstring> createdFiles;
    std::vector<std::wstring> createdDirs;
    std::vector<std::wstring> createdLinks;   // shortcuts we dropped in the shell folders

    // One copy per package: held for the whole life of the process and released by the OS on exit,
    // even a crash, so a stuck package never locks itself out on the next run.
    HANDLE instanceMutex = nullptr;
    uint64_t instanceKey = 0;     // identifies this package's window to a later launch

    std::vector<Btn> buttons;
    int hoverBtn = 0;
    int pressedBtn = 0;
    bool mouseTracked = false;

    BackBuffer bb;
};

SfxApp* g_app = nullptr;

// Only failures need the extra height; every other state keeps the compact one-row layout. The
// extra room is measured from the message itself, so a two-line failure does not open a card with
// a three-line hole in it.
int ClientHeightFor(const SfxApp& app) {
    if (app.state != State::Error && app.state != State::LaunchError) return kNormalH;
    return app.errorH > 0 ? app.errorH : kTallH;
}

// Wraps the message exactly like DrawTextWrapped will, then turns the line count into a window
// height. Cheap enough to redo on every failure and on a DPI change.
void MeasureErrorCard(SfxApp& app) {
    app.errorH = 0;
    if (!app.fonts.line || app.errorText.empty()) return;
    Bitmap probe(1, 1);
    Graphics g(&probe);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.ScaleTransform(app.scale, app.scale);
    StringFormat fmt;
    fmt.SetAlignment(StringAlignmentNear);
    fmt.SetLineAlignment(StringAlignmentNear);
    fmt.SetFormatFlags(StringFormatFlagsLineLimit);
    fmt.SetTrimming(StringTrimmingEllipsisWord);
    RectF box(0.0f, 0.0f, (float)kLogicalW - kPad * 2.0f, 2000.0f);
    RectF out;
    g.MeasureString(app.errorText.c_str(), (INT)app.errorText.size(), app.fonts.line, box, &fmt, &out);
    const float textH = out.Height + 1.0f;
    int total = (int)(kBarY + 20.0f + textH + 26.0f + kBtnH + kBottomPad + 0.5f);
    if (total > kTallH) total = kTallH;
    if (total < kNormalH + 20) total = kNormalH + 20;
    app.errorH = total;
}

const wchar_t* T(const wchar_t* zh, const wchar_t* en) {
    return g_app && g_app->lang == UiLang::En ? en : zh;
}

// ---------------------------------------------------------------------------
// Archive loading
// ---------------------------------------------------------------------------

bool IsAbsolutePath(const std::wstring& p) {
    if (p.size() >= 3 && iswalpha(p[0]) && p[1] == L':' && (p[2] == L'\\' || p[2] == L'/')) return true;
    if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\') return true;
    return false;
}

std::wstring ReplaceNoCase(const std::wstring& s, const std::wstring& from, const std::wstring& to) {
    if (from.empty()) return s;
    std::wstring out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        if (i + from.size() <= s.size() && _wcsnicmp(s.c_str() + i, from.c_str(), from.size()) == 0) {
            out += to;
            i += from.size();
        } else {
            out += s[i++];
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Host bitness
// ---------------------------------------------------------------------------
// The 32-bit build of the stub also runs on 64-bit Windows, under WOW64, and there Windows quietly
// gives the process the 32-bit view of the machine: %ProgramFiles% reads as "Program Files (x86)"
// and every access to System32 is redirected to SysWOW64. Both would be wrong here. A package's
// paths are written once, on the builder, and have to mean the same folder on every machine that
// opens the package - otherwise the same file unpacks to two different places depending on the OS,
// and a dual-arch package would drop its 64-bit program into the 32-bit folder. So a 32-bit stub on
// a 64-bit host behaves like a 64-bit installer: it reads the 64-bit variables and works without
// redirection.
bool UnderWow64() {
    static int cached = -1;
    if (cached < 0) {
        BOOL b = FALSE;
        cached = (IsWow64Process(GetCurrentProcess(), &b) && b) ? 1 : 0;
    }
    return cached == 1;
}

// Redirection is a per-thread switch, so every thread that touches the file system calls this first.
// Nothing reverts it: the stub is a short-lived process and the child it starts is a process of its
// own with its own state.
void DisableRedirectionIfWow64() {
    if (!UnderWow64()) return;
    PVOID was = nullptr;
    Wow64DisableWow64FsRedirection(&was);
}

// ExpandEnvironmentStrings reads whatever block the process was given, so under WOW64 it returns the
// 32-bit Program Files no matter what the thread's redirection state is. Pointing the two variables
// that differ at their ProgramW6432 twins is how a 32-bit process asks for the 64-bit folder.
std::wstring ExpandEnvironmentHost(const std::wstring& s) {
    std::wstring t = s;
    if (UnderWow64()) {
        t = ReplaceNoCase(t, L"%ProgramFiles%", L"%ProgramW6432%");
        t = ReplaceNoCase(t, L"%CommonProgramFiles%", L"%CommonProgramW6432%");
    }
    return ExpandEnvironment(t);
}

// Which program this package should start, and which one a shortcut should point at. A dual-arch
// package carries two; on 64-bit Windows the 64-bit one is the point of the exercise. Everything
// else - an x86 package, or any package on a 32-bit Windows - has exactly one launcher.
const std::wstring& LaunchTarget(const Archive& ar) {
    if (UnderWow64() && !ar.runPath64.empty()) return ar.runPath64;
    return ar.runPath;
}


// CON, NUL, COM1... are reserved in every directory, not only in C:\: a package carrying one would
// make the extractor open a device instead of creating a file, so "extract into this folder" would
// silently write into the null device or, for CON, into whatever console the process is attached
// to. No legitimate folder content is named this way, so the whole package is refused.
bool IsReservedDeviceName(const std::wstring& part) {
    const std::wstring base = ToLower(part.substr(0, part.find(L'.')));
    if (base.empty()) return false;
    if (base == L"con" || base == L"prn" || base == L"aux" || base == L"nul") return true;
    // COM1-COM9 and LPT1-LPT9, including the legacy form without a port.
    if (base.size() == 4 && (base.compare(0, 3, L"com") == 0 || base.compare(0, 3, L"lpt") == 0)) {
        return base[3] >= L'1' && base[3] <= L'9';
    }
    return false;
}

bool IsValidRelPath(const std::wstring& rel) {
    if (rel.empty() || rel.size() > 30000) return false;
    if (rel[0] == L'\\' || rel[0] == L'/' || rel.find(L':') != std::wstring::npos) return false;
    size_t i = 0;
    while (i < rel.size()) {
        size_t j = rel.find_first_of(L"\\/", i);
        std::wstring part = rel.substr(i, j == std::wstring::npos ? std::wstring::npos : j - i);
        if (part.empty() || part == L"." || part == L"..") return false;
        if (part.back() == L' ' || part.back() == L'.') return false;
        for (wchar_t c : part) {
            if (c < 32 || c == L'<' || c == L'>' || c == L'"' || c == L'|' || c == L'?' || c == L'*') return false;
        }
        if (IsReservedDeviceName(part)) return false;
        if (j == std::wstring::npos) break;
        i = j + 1;
    }
    return true;
}

std::wstring NormalizeRel(std::wstring p) {
    for (auto& c : p) if (c == L'/') c = L'\\';
    return p;
}

std::wstring CorruptText() {
    return T(L"安装包已损坏、不完整或已被修改，无法释放。", L"The package is corrupted, incomplete, or has been modified.");
}

// Authenticode stores its signature as a PE certificate table appended to the very end of the file,
// which would push the archive footer out of last position. The signature is not part of the
// archive, so the footer is located from the *logical* end of the image instead: the start of the
// certificate table when its directory entry says the table reaches the end of the file, otherwise
// the end of the file itself.
//
// The directory entry decides nothing on its own. Whatever offset it yields is checked again below
// against the footer's own fields (and then against the header, config and metadata CRCs), so a
// corrupt or hand-edited PE header can only make a package unreadable — never make it read a
// different set of bytes as the archive.
uint64_t LogicalFileEnd(HANDLE f, uint64_t fileSize) {
    unsigned char dos[2] = {};
    if (!ReadFileAt(f, 0, dos, sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z') return fileSize;

    uint32_t lfanew = 0;
    if (!ReadFileAt(f, 0x3C, &lfanew, sizeof(lfanew))) return fileSize;
    if (lfanew < 64 || (uint64_t)lfanew + 24 > fileSize) return fileSize;

    uint32_t sig = 0;
    if (!ReadFileAt(f, lfanew, &sig, sizeof(sig)) || sig != 0x00004550u) return fileSize; // "PE\0\0"

    const uint64_t optHeader = (uint64_t)lfanew + 4 + 20; // signature + COFF header
    uint16_t magic = 0;
    if (!ReadFileAt(f, optHeader, &magic, sizeof(magic))) return fileSize;
    // PE32 has a 96-byte fixed part before the directories, PE32+ has 112.
    uint64_t dirBase = 0;
    if (magic == 0x20B) dirBase = optHeader + 112;
    else if (magic == 0x10B) dirBase = optHeader + 96;
    else return fileSize;

    // Data directory 4 is the certificate table: { offset, size } in file coordinates.
    uint32_t certOffset = 0, certSize = 0;
    if (!ReadFileAt(f, dirBase + 4 * 8, &certOffset, sizeof(certOffset)) ||
        !ReadFileAt(f, dirBase + 4 * 8 + 4, &certSize, sizeof(certSize))) {
        return fileSize;
    }
    if (certOffset == 0 || certSize == 0) return fileSize;
    // signtool always leaves the table last. Anything else is not something we know how to skip.
    if ((uint64_t)certOffset + certSize != fileSize) return fileSize;
    return certOffset;
}

bool LoadArchive(SfxApp& app, const std::wstring& targetOverride, bool noRun, std::wstring& err) {
    Archive& ar = app.ar;
    std::wstring exePath = GetExePath();
    ar.exeDir = DirName(exePath);
    ar.file = CreateFileW(MakeLongPath(exePath).c_str(), GENERIC_READ,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (ar.file == INVALID_HANDLE_VALUE) {
        err = FormatStr(T(L"无法打开自身文件：%s", L"Cannot open the package file: %s"), exePath.c_str());
        return false;
    }
    uint64_t fileSize = GetFileSize64(ar.file);
    if (fileSize < sizeof(Footer) + sizeof(ArchiveHeader)) { err = CorruptText(); return false; }

    // A signed package carries its signature after the footer, so the footer is the last thing
    // before the certificate table rather than the last thing in the file.
    const uint64_t logicalEnd = LogicalFileEnd(ar.file, fileSize);
    if (logicalEnd < sizeof(Footer) + sizeof(ArchiveHeader)) { err = CorruptText(); return false; }

    Footer footer{};
    if (!ReadFileAt(ar.file, logicalEnd - sizeof(Footer), &footer, sizeof(footer)) ||
        footer.magic != kFooterMagic || footer.version != kFormatVersion ||
        footer.archive_offset > fileSize || footer.archive_size > fileSize ||
        footer.archive_offset + footer.archive_size + sizeof(Footer) != logicalEnd) {
        err = CorruptText();
        return false;
    }
    ar.archiveOffset = footer.archive_offset;
    ar.archiveSize = footer.archive_size;
    if (ar.archiveSize < sizeof(ArchiveHeader)) { err = CorruptText(); return false; }

    ArchiveHeader header{};
    if (!ReadFileAt(ar.file, ar.archiveOffset, &header, sizeof(header)) ||
        header.magic != kArchiveMagic || header.version != kFormatVersion ||
        header.header_size != sizeof(ArchiveHeader) || header.config_size > 16 * 1024 * 1024) {
        err = CorruptText();
        return false;
    }
    std::vector<uint8_t> config(header.config_size);
    if (header.config_size > 0 &&
        !ReadFileAt(ar.file, ar.archiveOffset + sizeof(ArchiveHeader), config.data(), (DWORD)config.size())) {
        err = CorruptText();
        return false;
    }
    ArchiveHeader hc = header;
    hc.header_crc = 0;
    uint32_t crc = (uint32_t)mz_crc32(0, (const unsigned char*)&hc, sizeof(hc));
    if (!config.empty()) crc = (uint32_t)mz_crc32(crc, config.data(), config.size());
    if (crc != header.header_crc || config.size() < sizeof(ConfigHead)) { err = CorruptText(); return false; }

    ConfigHead ch{};
    memcpy(&ch, config.data(), sizeof(ch));
    uint64_t needCfg = (uint64_t)sizeof(ConfigHead) + ch.target_len + ch.run_len + ch.args_len + ch.name_len +
                       ch.name_en_len + ch.run64_len;
    if (needCfg != config.size()) { err = CorruptText(); return false; }
    size_t off = sizeof(ConfigHead);
    auto take = [&](uint32_t len, std::wstring& out) -> bool {
        if (off + len > config.size()) return false;
        bool ok = true;
        std::string s((const char*)config.data() + off, len);
        out = Utf8ToWide(s, &ok);
        off += len;
        return ok;
    };
    std::wstring cfgTarget, cfgRun, cfgArgs, cfgName, cfgNameEn, cfgRun64;
    if (!take(ch.target_len, cfgTarget) || !take(ch.run_len, cfgRun) ||
        !take(ch.args_len, cfgArgs) || !take(ch.name_len, cfgName) ||
        !take(ch.name_en_len, cfgNameEn) || !take(ch.run64_len, cfgRun64)) {
        err = CorruptText();
        return false;
    }

    if (header.meta_size > 512ULL * 1024 * 1024 ||
        header.meta_offset > header.meta_offset + header.meta_size ||
        header.meta_offset + header.meta_size > ar.archiveSize ||
        header.data_offset > header.meta_offset || header.data_offset < sizeof(ArchiveHeader) + config.size()) {
        err = CorruptText();
        return false;
    }
    ar.metaOffsetRel = header.meta_offset;
    ar.metaSize = header.meta_size;
    ar.dataOffsetAbs = ar.archiveOffset; // entry.offset is relative to the archive start
    ar.totalRaw = header.total_uncompressed;
    ar.totalComp = header.total_compressed;
    ar.solid = (header.flags & kArchiveSolid) != 0;
    ar.dataAbs = ar.archiveOffset + header.data_offset;
    ar.dataSize = header.meta_offset - header.data_offset;
    if (ar.solid && (ar.dataSize < sizeof(SolidHead) || ar.dataSize != header.total_compressed)) {
        err = CorruptText();
        return false;
    }

    std::vector<uint8_t> meta((size_t)header.meta_size);
    if (header.meta_size > 0 &&
        !ReadFileAt(ar.file, ar.archiveOffset + header.meta_offset, meta.data(), (DWORD)meta.size())) {
        err = CorruptText();
        return false;
    }
    uint32_t acrc = (uint32_t)mz_crc32(0, (const unsigned char*)&header, sizeof(header));
    if (!config.empty()) acrc = (uint32_t)mz_crc32(acrc, config.data(), config.size());
    if (!meta.empty()) acrc = (uint32_t)mz_crc32(acrc, meta.data(), meta.size());
    if (acrc != footer.archive_crc) { err = CorruptText(); return false; }

    // Parse metadata
    size_t p = 0;
    int seenFiles = 0, seenDirs = 0;
    uint64_t sumComp = 0, sumRaw = 0, solidRawPos = 0, streamRawSum = 0;
    uint64_t rawSum = 0, rawEndMax = 0;
    while (p < meta.size()) {
        if (p + sizeof(MetaEntry) > meta.size()) { err = CorruptText(); return false; }
        MetaEntry me{};
        memcpy(&me, meta.data() + p, sizeof(me));
        p += sizeof(me);
        if (p + me.name_len > meta.size() || me.name_len == 0) { err = CorruptText(); return false; }
        bool ok = true;
        std::string u8((const char*)meta.data() + p, me.name_len);
        std::wstring rel = Utf8ToWide(u8, &ok);
        p += me.name_len;
        if (!ok || !IsValidRelPath(rel)) { err = CorruptText(); return false; }
        rel = NormalizeRel(rel);
        Entry e;
        e.rel = rel;
        e.full = JoinPath(ar.targetDir, rel);
        e.mtime = me.mtime;
        e.attributes = me.attributes;
        e.offset = me.offset;
        e.comp_size = me.comp_size;
        e.uncomp_size = me.uncomp_size;
        e.crc32 = me.crc32;
        e.flags = me.flags;
        if (me.type == kEntryDir) {
            if (me.offset != 0 || me.comp_size != 0 || me.uncomp_size != 0) { err = CorruptText(); return false; }
            e.is_dir = true;
            ++seenDirs;
        } else if (me.type == kEntryFile) {
            if (ar.solid) {
                // A solid archive holds two kinds of file: slices of the shared stream, listed in
                // the order they were concatenated, and verbatim copies kept beside it because
                // compressing them would only add overhead.
                if (me.flags & ~(kEntryBcj | kEntrySolidRaw)) { err = CorruptText(); return false; }
                if (me.flags & kEntrySolidRaw) {
                    if (me.flags != kEntrySolidRaw || me.comp_size != me.uncomp_size) {
                        err = CorruptText();
                        return false;
                    }
                    rawSum += me.uncomp_size;
                    if (me.offset + me.comp_size > rawEndMax) rawEndMax = me.offset + me.comp_size;
                } else {
                    if (me.comp_size != 0 || me.offset != solidRawPos ||
                        me.offset > header.total_uncompressed ||
                        me.uncomp_size > header.total_uncompressed - me.offset) {
                        err = CorruptText();
                        return false;
                    }
                    solidRawPos += me.uncomp_size;
                    streamRawSum += me.uncomp_size;
                }
            } else {
                const bool isLzma = me.flags == kEntryLzma || me.flags == kEntryLzmaBcj;
                if (me.flags != kEntryStored && me.flags != kEntryDeflate && !isLzma) { err = CorruptText(); return false; }
                if (me.offset < header.data_offset || me.offset > header.meta_offset || me.comp_size > header.meta_offset - me.offset) { err = CorruptText(); return false; }
                if (me.flags == kEntryStored && me.comp_size != me.uncomp_size) { err = CorruptText(); return false; }
                if (me.flags != kEntryStored && me.uncomp_size == 0) { err = CorruptText(); return false; }
                if (isLzma && me.comp_size <= kLzmaPropsSize) { err = CorruptText(); return false; }
                sumComp += me.comp_size;
            }
            sumRaw += me.uncomp_size;
            ++seenFiles;
        } else {
            err = CorruptText();
            return false;
        }
        ar.entries.push_back(std::move(e));
    }
    if ((uint32_t)seenFiles != header.file_count || (uint32_t)seenDirs != header.dir_count ||
        sumRaw != header.total_uncompressed) {
        err = CorruptText();
        return false;
    }
    if (ar.solid) {
        // The stream header says how long the compressed part is; the verbatim region runs from
        // there to the metadata table, and its length must match what the entries claim.
        SolidHead sh{};
        if (!ReadFileAt(ar.file, ar.dataAbs, &sh, sizeof(sh)) || sh.magic != kSolidMagic ||
            sh.uncomp_size != streamRawSum || rawEndMax != rawSum ||
            sh.comp_size > header.total_compressed ||
            header.total_compressed - sh.comp_size != sizeof(SolidHead) + rawSum) {
            err = CorruptText();
            return false;
        }
        ar.streamComp = sh.comp_size;
        ar.rawSize = rawSum;
        ar.rawBaseAbs = ar.dataAbs + sizeof(SolidHead) + sh.comp_size;
    } else if (sumComp != header.total_compressed) {
        err = CorruptText();
        return false;
    }
    ar.fileCount = seenFiles;
    ar.dirCount = seenDirs;

    // Resolve target folder
    std::wstring target = Trim(targetOverride.empty() ? cfgTarget : targetOverride);
    if (target.empty()) {
        target = JoinPath(ar.exeDir, cfgName.empty() ? L"Package" : cfgName);
    } else {
        target = ReplaceNoCase(target, L"%EXEDIR%", ar.exeDir);
        target = ExpandEnvironmentHost(target);
        if (!IsAbsolutePath(target)) target = JoinPath(ar.exeDir, target);
    }
    target = NormalizePath(target);
    if (target.empty()) { err = CorruptText(); return false; }
    ar.targetDir = target;
    // Entry full paths depend on the final target dir
    for (auto& e : ar.entries) e.full = JoinPath(ar.targetDir, e.rel);

    ar.packageName = cfgName.empty() ? FileStem(exePath) : cfgName;
    // The title bar, the progress card and the shortcut all show this one, so they never read
    // "Acme_单文件". packageName keeps the raw stem because the default target folder is named
    // after the EXE and has to match what the user sees in Explorer.
    ar.displayName = StripPackagingSuffix(ar.packageName);
    if (ar.displayName.empty()) ar.displayName = ar.packageName;
    // The author may have written an English name for the systems where the Chinese one would show
    // as boxes. It is display-only: the folder on disk and the diagnostics keep the original name.
    ar.displayNameEn = StripPackagingSuffix(Trim(cfgNameEn));
    if (app.lang == UiLang::En && !ar.displayNameEn.empty()) ar.displayName = ar.displayNameEn;
    ar.runArgs = cfgArgs;
    ar.runPath = NormalizeRel(Trim(cfgRun));
    // Three values, two bits: 64-bit, 32-bit, dual. The fourth combination was never defined, so a
    // package claiming it did not come out of this builder.
    const uint32_t archBits = ch.flags & kConfigArchMask;
    if (archBits == kConfigArchMask) { err = CorruptText(); return false; }
    // A dual-arch package names the launcher for 64-bit Windows next to the one for 32-bit. Only
    // dual packages are read for it: a single-arch package has no business carrying a second path,
    // and honouring a stray one would start a program its author never pointed at.
    if (archBits == kConfigArchDual) ar.runPath64 = NormalizeRel(Trim(cfgRun64));
    if (!ar.runPath64.empty() && !IsValidRelPath(ar.runPath64)) { err = CorruptText(); return false; }
    ar.runAfter = ((ch.flags & kConfigRunAfter) != 0) && !ar.runPath.empty() && !noRun;
    if (ar.runAfter && !IsValidRelPath(ar.runPath)) { err = CorruptText(); return false; }
    ar.keepExisting = (ch.flags & kConfigKeepExisting) != 0;
    ar.hideFiles = (ch.flags & kConfigHideFiles) != 0;
    ar.hideDir = (ch.flags & kConfigHideDir) != 0;
    // Deleting only makes sense once there is a program whose exit we can wait for; without one
    // the files would vanish before anyone could use them.
    ar.deleteAfterRun = ((ch.flags & kConfigDeleteAfterRun) != 0) && ar.runAfter;
    ar.silent = (ch.flags & kConfigSilent) != 0;
    // A shortcut is only useful if there is something to link to.
    ar.desktopShortcut = ((ch.flags & kConfigDesktopShortcut) != 0) && !ar.runPath.empty();
    ar.startMenuShortcut = ((ch.flags & kConfigStartMenuShortcut) != 0) && !ar.runPath.empty();
    return true;
}

// ---------------------------------------------------------------------------
// Extraction worker
// ---------------------------------------------------------------------------

struct HandleGuard {
    HANDLE h = INVALID_HANDLE_VALUE;
    explicit HandleGuard(HANDLE x = INVALID_HANDLE_VALUE) : h(x) {}
    ~HandleGuard() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    void Close() { if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); h = INVALID_HANDLE_VALUE; } }
    bool valid() const { return h != INVALID_HANDLE_VALUE; }
};

bool EnsureDirTracked(const std::wstring& dir, std::vector<std::wstring>& created, std::wstring& err) {
    if (dir.empty()) return true;
    if (IsDirectory(dir)) return true;
    if (PathExists(dir)) {
        err = FormatStr(T(L"目标路径不是文件夹：%s", L"Destination path is not a folder: %s"), dir.c_str());
        return false;
    }
    std::wstring parent = DirName(dir);
    if (parent != dir && !parent.empty()) {
        if (!EnsureDirTracked(parent, created, err)) return false;
    }
    if (CreateDirectoryW(MakeLongPath(dir).c_str(), nullptr)) {
        created.push_back(dir);
        return true;
    }
    DWORD e = GetLastError();
    if (e == ERROR_ALREADY_EXISTS && IsDirectory(dir)) return true;
    err = FormatStr(T(L"无法创建文件夹：%s\n%s", L"Cannot create folder: %s\n%s"), dir.c_str(), Win32ErrorText(e).c_str());
    return false;
}

void ClearReadOnly(const std::wstring& path);

void CleanupCreated(SfxApp& app) {
    // Links go first: a shortcut is worthless once the file it points at is gone, and deleting it
    // last would leave a broken entry behind if one of the file deletions failed.
    for (auto it = app.createdLinks.rbegin(); it != app.createdLinks.rend(); ++it) {
        ClearReadOnly(*it);
        DeleteFileW(MakeLongPath(*it).c_str());
    }
    for (auto it = app.createdFiles.rbegin(); it != app.createdFiles.rend(); ++it) {
        ClearReadOnly(*it);
        DeleteFileW(MakeLongPath(*it).c_str());
    }
    for (auto it = app.createdDirs.rbegin(); it != app.createdDirs.rend(); ++it) {
        ClearReadOnly(*it);
        RemoveDirectoryW(MakeLongPath(*it).c_str());
    }
    app.createdLinks.clear();
    app.createdFiles.clear();
    app.createdDirs.clear();
}

// Adds the hidden attribute without discarding the others: the archive bit that Explorer's
// "modified since" logic looks at stays intact.
void MarkHidden(const std::wstring& path) {
    DWORD attrs = GetFileAttributesW(MakeLongPath(path).c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return;
    SetFileAttributesW(MakeLongPath(path).c_str(), attrs | FILE_ATTRIBUTE_HIDDEN);
}

// The attribute bits an archive is allowed to put back. Everything else is either structural
// (DIRECTORY, REPARSE_POINT would turn a plain file into a folder or a link), owned by the volume
// (COMPRESSED, ENCRYPTED), or meaningless for a file the extractor just created - restoring one of
// those from a stale archive is how an extraction ends up failing for no visible reason.
constexpr DWORD kRestorableAttrs = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN |
                                   FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE |
                                   FILE_ATTRIBUTE_NOT_CONTENT_INDEXED;

// Puts back the attributes the file or folder had when it was packed, so a package of, say, a
// read-only config set behaves like the original folder instead of silently making everything
// writable. Best effort: an archive entry with no recorded attributes keeps whatever it has.
void RestoreAttributes(const std::wstring& path, uint32_t stored) {
    const DWORD want = (DWORD)stored & kRestorableAttrs;
    if (want == 0) return;
    const std::wstring full = MakeLongPath(path);
    const DWORD current = GetFileAttributesW(full.c_str());
    if (current == INVALID_FILE_ATTRIBUTES) return;
    const DWORD merged = (current & ~kRestorableAttrs) | want;
    if (merged == current) return;
    SetFileAttributesW(full.c_str(), merged);
}

// A read-only file cannot be deleted or moved, so anything the extractor created has to lose that
// bit before the rollback tries to remove it.
void ClearReadOnly(const std::wstring& path) {
    const std::wstring full = MakeLongPath(path);
    const DWORD attrs = GetFileAttributesW(full.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_READONLY) == 0) return;
    SetFileAttributesW(full.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
}

// A .lnk pointing at the extracted program. Failures are swallowed on purpose: a shortcut is a
// convenience, and failing an otherwise finished extraction over one would be far worse than
// quietly leaving it out.
bool CreateShortcut(const std::wstring& linkPath, const std::wstring& target, const std::wstring& args,
                    const std::wstring& workDir, const std::wstring& desc) {
    // Shell links are COM objects, and this is called from the extraction thread, which has no
    // apartment of its own: without this every CoCreateInstance below fails with
    // CO_E_NOTINITIALIZED and the shortcut is silently skipped. S_FALSE (already initialised here)
    // must not be balanced with CoUninitialize, and RPC_E_CHANGED_MODE still allows the call.
    struct ComScope {
        HRESULT hr;
        ComScope() : hr(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {}
        ~ComScope() { if (hr == S_OK) CoUninitialize(); }
    } com;
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW,
                                (void**)&link)) || !link) {
        return false;
    }
    link->SetPath(target.c_str());
    link->SetWorkingDirectory(workDir.c_str());
    if (!args.empty()) link->SetArguments(args.c_str());
    if (!desc.empty()) link->SetDescription(desc.c_str());
    bool ok = false;
    IPersistFile* pf = nullptr;
    if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, (void**)&pf)) && pf) {
        ok = SUCCEEDED(pf->Save(linkPath.c_str(), TRUE));
        pf->Release();
    }
    link->Release();
    return ok;
}

// Places the shortcut in one of the shell folders. The link carries the package's display name, so
// it reads like a program on the desktop instead of "Acme_单文件", and characters Windows rejects in
// a file name are folded to '_' rather than making the whole save fail.
void MakeShortcutFor(SfxApp& app, int csidl) {
    const Archive& ar = app.ar;
    wchar_t dir[MAX_PATH * 2] = { 0 };
    if (FAILED(SHGetFolderPathW(nullptr, csidl, nullptr, SHGFP_TYPE_CURRENT, dir)) || !dir[0]) return;
    // The link has to point at the program this machine would actually run: on 64-bit Windows a
    // dual-arch package installs two, and a shortcut to the 32-bit one would quietly bypass the
    // 64-bit build the package was made to deliver.
    const std::wstring target = JoinPath(ar.targetDir, LaunchTarget(ar));
    std::wstring name = ar.displayName.empty() ? FileStem(target) : ar.displayName;
    for (auto& c : name) {
        if (c && wcschr(L"\\/:*?\"<>|", c)) c = L'_';
    }
    if (name.empty()) return;
    const std::wstring link = JoinPath(dir, name + L".lnk");
    if (CreateShortcut(link, target, ar.runArgs, DirName(target), ar.displayName)) {
        // Remembered so a "delete what we extracted" run can take the link down with the files.
        app.createdLinks.push_back(link);
    }
}

// ---------------------------------------------------------------------------
// Solid stream reader
//
// A solid archive keeps one compressed stream for the whole folder, and the metadata table lists
// the files in exactly the order they were concatenated. So instead of seeking per entry this
// reader simply hands out plain bytes and the extraction loop slices them off in table order.
// ---------------------------------------------------------------------------

struct SolidStream {
    Archive* ar = nullptr;
    HANDLE f = INVALID_HANDLE_VALUE;
    bool lzma = false;
    CLzmaDec dec{};
    bool decReady = false;
    uint64_t payloadLeft = 0;
    uint64_t payloadSize = 0;
    uint64_t consumed = 0;
    std::vector<uint8_t> inBuf;
    size_t inLen = 0, inPos = 0;
    std::vector<uint8_t> stash;
    size_t stashPos = 0, stashLen = 0;
    bool finished = false, corrupt = false, ioFail = false;
    DWORD winErr = 0;

    bool Open() {
        SolidHead sh{};
        if (!ReadFileAt(ar->file, ar->dataAbs, &sh, sizeof(sh))) { corrupt = true; return false; }
        if (sh.magic != kSolidMagic || sh.comp_size > ar->dataSize - sizeof(SolidHead) ||
            sh.uncomp_size > ar->totalRaw) {
            corrupt = true;
            return false;
        }
        payloadSize = sh.comp_size;
        payloadLeft = sh.comp_size;
        inBuf.resize(64 * 1024);
        stash.resize(64 * 1024);
        if (sh.codec == kSolidStored) {
            lzma = false;
        } else if (sh.codec == kSolidLzma && sh.props_size == kLzmaPropsSize) {
            lzma = true;
            LzmaDec_Construct(&dec);
            if (LzmaDec_Allocate(&dec, (const Byte*)sh.props, (unsigned)kLzmaPropsSize, &g_Alloc) != SZ_OK) {
                corrupt = true;
                return false;
            }
            decReady = true;
            LzmaDec_Init(&dec);
        } else {
            corrupt = true;
            return false;
        }
        f = ar->file;
        if (!SetFilePointer64(f, ar->dataAbs + sizeof(SolidHead))) { corrupt = true; return false; }
        return true;
    }

    void Close() {
        if (decReady) { LzmaDec_Free(&dec, &g_Alloc); decReady = false; }
    }

    // Up to cap plain bytes; 0 only once the stream is over (or has failed).
    size_t Read(uint8_t* dst, size_t cap) {
        if (finished || corrupt || ioFail) return 0;
        if (!lzma) {
            DWORD want = (DWORD)(payloadLeft > cap ? cap : payloadLeft);
            if (want == 0) { finished = true; return 0; }
            DWORD got = 0;
            if (!ReadFile(f, dst, want, &got, nullptr) || got == 0) {
                ioFail = true; winErr = GetLastError(); return 0;
            }
            payloadLeft -= got;
            consumed += got;
            return got;
        }
        for (;;) {
            if (inLen == 0 && payloadLeft > 0) {
                DWORD want = (DWORD)(payloadLeft > inBuf.size() ? inBuf.size() : payloadLeft);
                DWORD got = 0;
                if (!ReadFile(f, inBuf.data(), want, &got, nullptr) || got == 0) {
                    ioFail = true; winErr = GetLastError(); return 0;
                }
                payloadLeft -= got;
                inLen = got;
                inPos = 0;
            }
            SizeT destLen = (SizeT)cap;
            SizeT srcLen = (SizeT)inLen;
            ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
            SRes r = LzmaDec_DecodeToBuf(&dec, dst, &destLen, inBuf.data() + inPos, &srcLen,
                                         LZMA_FINISH_ANY, &status);
            inPos += srcLen;
            inLen -= srcLen;
            if (r != SZ_OK) { corrupt = true; return 0; }
            consumed = payloadSize - payloadLeft - inLen;
            if (destLen > 0) return (size_t)destLen;
            if (status == LZMA_STATUS_FINISHED_WITH_MARK) { finished = true; return 0; }
            if (srcLen == 0 && inLen == 0 && payloadLeft == 0) { corrupt = true; return 0; }
        }
    }

    // Fills exactly want bytes unless the stream ends early.
    size_t Take(uint8_t* dst, size_t want) {
        size_t got = 0;
        while (got < want) {
            if (stashPos < stashLen) {
                size_t n = want - got;
                if (n > stashLen - stashPos) n = stashLen - stashPos;
                memcpy(dst + got, stash.data() + stashPos, n);
                stashPos += n;
                got += n;
                continue;
            }
            const size_t n = Read(stash.data(), stash.size());
            if (n == 0) break;
            stashLen = n;
            stashPos = 0;
        }
        return got;
    }
};

DWORD WINAPI WorkerThread(LPVOID param) {
    SfxApp* app = (SfxApp*)param;
    Archive& ar = app->ar;
    // The redirection switch belongs to the thread, not the process, so the worker turns it off for
    // itself too - otherwise every file it writes lands in the WOW64 mirror of the folder the window
    // just named.
    DisableRedirectionIfWow64();
    const int totalFiles = ar.fileCount;
    std::vector<uint8_t> inBuf(64 * 1024), outBuf(64 * 1024);
    uint64_t lastTick = 0;
    uint64_t compBase = 0;
    int filesDone = 0;

    auto postProgress = [&](const std::wstring& cur, uint64_t doneComp, bool force) {
        uint64_t now = GetTickCount64();
        if (!force && now - lastTick < 33) return;
        lastTick = now;
        ProgressMsg* m = new ProgressMsg();
        m->filesDone = filesDone;
        m->filesTotal = totalFiles;
        m->doneComp = doneComp > ar.totalComp ? ar.totalComp : doneComp;
        m->totalComp = ar.totalComp;
        m->current = cur;
        if (ar.totalComp > 0) m->permille = (int)((m->doneComp * 1000) / ar.totalComp);
        else m->permille = totalFiles > 0 ? filesDone * 1000 / totalFiles : 1000;
        if (m->permille > 1000) m->permille = 1000;
        if (!PostMessageW(app->hwnd, WM_APP_PROGRESS, 0, (LPARAM)m)) delete m;
    };

    auto finishError = [&](const std::wstring& text) {
        DbgLog(L"finishError: %s", text.c_str());
        FlushLog();
        CleanupCreated(*app);
        TextMsg* m = new TextMsg{ text };
        if (!PostMessageW(app->hwnd, WM_APP_ERROR, 0, (LPARAM)m)) delete m;
    };
    auto finishCanceled = [&]() {
        CleanupCreated(*app);
        PostMessageW(app->hwnd, WM_APP_CANCELED, 0, 0);
    };
    auto isCanceled = [&]() { return app->cancel.load(std::memory_order_relaxed); };

    postProgress(L"", 0, true);
    DbgLog(L"worker start: entries=%d files=%d totalComp=%llu target=%s", (int)ar.entries.size(), totalFiles,
           (unsigned long long)ar.totalComp, ar.targetDir.c_str());

    std::wstring err;
    if (!EnsureDirTracked(ar.targetDir, app->createdDirs, err)) { finishError(err); return 0; }

    // Create directories first (entries are stored dirs-first, parents before children).
    for (auto& e : ar.entries) {
        if (isCanceled()) { finishCanceled(); return 0; }
        if (!e.is_dir) continue;
        if (!EnsureDirTracked(e.full, app->createdDirs, err)) { finishError(err); return 0; }
    }

    if (ar.solid) {
        SolidStream ss;
        ss.ar = &ar;
        if (!ss.Open()) { finishError(CorruptText()); return 0; }
        std::vector<uint8_t> plain(64 * 1024 + 64);
        bool failed = false;
        for (auto& e : ar.entries) {
            if (e.is_dir) continue;
            if (isCanceled()) { ss.Close(); finishCanceled(); return 0; }

            std::wstring parent = DirName(e.full);
            if (!EnsureDirTracked(parent, app->createdDirs, err)) { ss.Close(); finishError(err); return 0; }

            DWORD attrs = GetFileAttributesW(MakeLongPath(e.full).c_str());
            bool existed = attrs != INVALID_FILE_ATTRIBUTES;
            if (existed && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
                ss.Close();
                finishError(FormatStr(T(L"无法覆盖文件夹：%s", L"Cannot overwrite a folder with a file: %s"), e.full.c_str()));
                return 0;
            }

            // A package built before the builder learned to leave them out can still carry a
            // thumbnail cache or a desktop.ini. Writing one into Program Files fails on permissions,
            // or because Explorer is holding it open, and failing the whole install over that is not
            // something the user can act on - so such an entry is dropped.
            const bool junk = IsSystemJunkFile(BaseName(e.rel));
            if (junk || (existed && ar.keepExisting)) {
                // The file the user already has stays untouched, but the shared stream still has to
                // be walked past this entry: the next file starts at the byte right after it.
                if (junk) DbgLog(L"skip junk entry %s", e.rel.c_str());
                uint64_t skip = (e.flags & kEntrySolidRaw) ? 0 : e.uncomp_size;
                while (skip > 0) {
                    if (isCanceled()) { ss.Close(); finishCanceled(); return 0; }
                    size_t want = (size_t)(skip > plain.size() - 64 ? plain.size() - 64 : skip);
                    const size_t got = ss.Take(plain.data(), want);
                    if (got == 0) { ss.Close(); finishError(CorruptText()); return 0; }
                    skip -= got;
                    postProgress(e.rel, ss.consumed, false);
                }
                ++filesDone;
                postProgress(e.rel, ss.consumed, false);
                continue;
            }

            // CREATE_ALWAYS cannot replace a read-only file, and stopping an install over a stray
            // attribute is not something the user can do anything about. The archived attributes are
            // applied again once the bytes are in place.
            if (existed) ClearReadOnly(e.full);

            HandleGuard out(CreateFileW(MakeLongPath(e.full).c_str(), GENERIC_WRITE, 0, nullptr,
                                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (!out.valid()) {
                DWORD winErr = GetLastError();
                std::wstring hint = (winErr == ERROR_ACCESS_DENIED)
                    ? T(L"\n请检查权限，或尝试以管理员身份运行。", L"\nCheck permissions, or try running as administrator.")
                    : L"";
                ss.Close();
                finishError(FormatStr(T(L"无法创建文件：%s\n%s%s", L"Cannot create file: %s\n%s%s"),
                                      e.full.c_str(), Win32ErrorText(winErr).c_str(), hint.c_str()));
                return 0;
            }
            if (!existed) app->createdFiles.push_back(e.full);

            if (e.flags & kEntrySolidRaw) {
                // Kept outside the stream because compressing it would only add overhead: copy it
                // straight from the verbatim region.
                DbgLog(L"solid raw entry %s size=%llu off=%llu crc=%08X", e.rel.c_str(),
                       (unsigned long long)e.uncomp_size, (unsigned long long)e.offset, e.crc32);
                if (!SetFilePointer64(ar.file, ar.rawBaseAbs + e.offset)) {
                    out.Close(); ss.Close(); finishError(CorruptText()); return 0;
                }
                uint64_t left = e.comp_size;
                uint64_t copied = 0;
                uint32_t crc = 0;
                DWORD winErr = 0;
                while (left > 0) {
                    if (isCanceled()) { out.Close(); ss.Close(); finishCanceled(); return 0; }
                    DWORD want = (DWORD)(left > inBuf.size() ? inBuf.size() : left);
                    DWORD got = 0;
                    if (!ReadFile(ar.file, inBuf.data(), want, &got, nullptr) || got == 0) {
                        out.Close(); ss.Close(); finishError(CorruptText()); return 0;
                    }
                    if (!WriteFileAll(out.h, inBuf.data(), got)) { winErr = GetLastError(); break; }
                    crc = (uint32_t)mz_crc32(crc, inBuf.data(), got);
                    left -= got;
                    copied += got;
                    postProgress(e.rel, sizeof(SolidHead) + ar.streamComp + e.offset + copied, false);
                }
                if (left > 0) {
                    out.Close(); ss.Close();
                    finishError(FormatStr(T(L"写入文件失败：%s\n%s", L"Failed to write file: %s\n%s"),
                                          e.full.c_str(), Win32ErrorText(winErr).c_str()));
                    return 0;
                }
                if (copied != e.uncomp_size || crc != e.crc32) {
                    DbgLog(L"solid raw FAIL file=%s produced=%llu crc=%08X want=%08X", e.rel.c_str(),
                           (unsigned long long)copied, crc, e.crc32);
                    out.Close(); ss.Close(); finishError(CorruptText()); return 0;
                }
            } else if (e.uncomp_size > 0) {
                DbgLog(L"solid entry %s bcj=%d size=%llu crc=%08X", e.rel.c_str(),
                       (int)(e.flags & kEntryBcj) != 0, (unsigned long long)e.uncomp_size, e.crc32);
                const bool bcj = (e.flags & kEntryBcj) != 0;
                BcjFilter filter;
                if (bcj) filter.Init(false);
                uint64_t produced = 0;
                uint32_t crc = 0;
                size_t carry = 0;
                DWORD winErr = 0;
                bool ioFail = false;
                while (produced < e.uncomp_size) {
                    if (isCanceled()) { out.Close(); ss.Close(); finishCanceled(); return 0; }
                    size_t want = (size_t)(e.uncomp_size - produced);
                    if (want > plain.size() - 64) want = plain.size() - 64;
                    const size_t got = ss.Take(plain.data() + carry, want);
                    if (got == 0) { failed = true; break; }
                    produced += got;
                    const size_t total = carry + got;
                    const size_t done = bcj ? filter.Convert(plain.data(), total) : total;
                    if (done > 0) {
                        if (!WriteFileAll(out.h, plain.data(), (DWORD)done)) { ioFail = true; winErr = GetLastError(); break; }
                        crc = (uint32_t)mz_crc32(crc, plain.data(), (unsigned)done);
                    }
                    if (done < total) memmove(plain.data(), plain.data() + done, total - done);
                    carry = total - done;
                    postProgress(e.rel, ss.consumed, false);
                }
                // Whatever the filter could not decide on at the very end was stored untouched.
                if (!ioFail && !failed && carry > 0) {
                    if (!WriteFileAll(out.h, plain.data(), (DWORD)carry)) { ioFail = true; winErr = GetLastError(); }
                    else crc = (uint32_t)mz_crc32(crc, plain.data(), (unsigned)carry);
                    carry = 0;
                }
                if (ioFail) {
                    out.Close(); ss.Close();
                    finishError(FormatStr(T(L"写入文件失败：%s\n%s", L"Failed to write file: %s\n%s"), e.full.c_str(), Win32ErrorText(winErr).c_str()));
                    return 0;
                }
                if (failed || produced != e.uncomp_size || crc != e.crc32) {
                    DbgLog(L"solid FAIL file=%s size=%llu produced=%llu crc=%08X want=%08X",
                           e.rel.c_str(), (unsigned long long)e.uncomp_size, (unsigned long long)produced, crc, e.crc32);
                    out.Close(); ss.Close(); finishError(CorruptText()); return 0;
                }
            }

            if (e.mtime != 0) {
                FILETIME ft;
                ft.dwLowDateTime = (DWORD)(e.mtime & 0xFFFFFFFFull);
                ft.dwHighDateTime = (DWORD)(e.mtime >> 32);
                SetFileTime(out.h, nullptr, nullptr, &ft);
            }
            out.Close();
            RestoreAttributes(e.full, e.attributes);
            if (ar.hideFiles) MarkHidden(e.full);
            ++filesDone;
            postProgress(e.rel, ss.consumed, false);
        }
        ss.Close();
        if (isCanceled()) { finishCanceled(); return 0; }
        postProgress(L"", ar.totalComp, true);
    } else for (auto& e : ar.entries) {
        if (e.is_dir) continue;
        if (isCanceled()) { finishCanceled(); return 0; }

        std::wstring parent = DirName(e.full);
        if (!EnsureDirTracked(parent, app->createdDirs, err)) { finishError(err); return 0; }

        DWORD attrs = GetFileAttributesW(MakeLongPath(e.full).c_str());
        bool existed = attrs != INVALID_FILE_ATTRIBUTES;
        if (existed && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            finishError(FormatStr(T(L"无法覆盖文件夹：%s", L"Cannot overwrite a folder with a file: %s"), e.full.c_str()));
            return 0;
        }

        // Same reasoning as the solid path: a thumbnail cache or a desktop.ini that made it into an
        // older package is not worth failing an install over.
        const bool junk = IsSystemJunkFile(BaseName(e.rel));
        if (junk || (existed && ar.keepExisting)) {
            // Leave the user's copy alone. Unlike the solid path there is no shared stream to keep
            // in step - every entry carries its own offset - so skipping really is free.
            if (junk) DbgLog(L"skip junk entry %s", e.rel.c_str());
            compBase += e.comp_size;
            ++filesDone;
            postProgress(e.rel, compBase, false);
            continue;
        }

        if (existed) ClearReadOnly(e.full);

        HandleGuard out(CreateFileW(MakeLongPath(e.full).c_str(), GENERIC_WRITE, 0, nullptr,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!out.valid()) {
            DWORD winErr = GetLastError();
            std::wstring hint = (winErr == ERROR_ACCESS_DENIED)
                ? T(L"\n请检查权限，或尝试以管理员身份运行。", L"\nCheck permissions, or try running as administrator.")
                : L"";
            finishError(FormatStr(T(L"无法创建文件：%s\n%s%s", L"Cannot create file: %s\n%s%s"),
                                  e.full.c_str(), Win32ErrorText(winErr).c_str(), hint.c_str()));
            return 0;
        }
        if (!existed) app->createdFiles.push_back(e.full);

        if (e.uncomp_size > 0) {
            DbgLog(L"entry %s flags=%u comp=%llu uncomp=%llu crc=%08X", e.rel.c_str(), (unsigned)e.flags,
                   (unsigned long long)e.comp_size, (unsigned long long)e.uncomp_size, e.crc32);
            if (!SetFilePointer64(ar.file, ar.dataOffsetAbs + e.offset)) {
                finishError(CorruptText());
                return 0;
            }
            if (e.flags == kEntryStored) {
                uint64_t left = e.comp_size;
                uint64_t written = 0;
                uint32_t crc = 0;
                while (left > 0) {
                    if (isCanceled()) { out.Close(); finishCanceled(); return 0; }
                    DWORD want = (DWORD)(left > inBuf.size() ? inBuf.size() : left);
                    DWORD got = 0;
                    if (!ReadFile(ar.file, inBuf.data(), want, &got, nullptr) || got == 0) {
                        out.Close(); finishError(CorruptText()); return 0;
                    }
                    if (!WriteFileAll(out.h, inBuf.data(), got)) {
                        DWORD winErr = GetLastError();
                        out.Close();
                        finishError(FormatStr(T(L"写入文件失败：%s\n%s", L"Failed to write file: %s\n%s"), e.full.c_str(), Win32ErrorText(winErr).c_str()));
                        return 0;
                    }
                    crc = (uint32_t)mz_crc32(crc, inBuf.data(), got);
                    left -= got;
                    written += got;
                    postProgress(e.rel, compBase + written, false);
                }
                if (written != e.uncomp_size || crc != e.crc32) {
                    out.Close(); finishError(CorruptText()); return 0;
                }
            } else if (e.flags == kEntryDeflate) {
                mz_stream s{};
                if (mz_inflateInit2(&s, -MZ_DEFAULT_WINDOW_BITS) != MZ_OK) {
                    out.Close(); finishError(CorruptText()); return 0;
                }
                uint64_t remaining = e.comp_size;
                uint64_t producedTotal = 0;
                uint32_t crc = 0;
                bool streamEnd = false;
                bool ioFail = false;
                bool corrupt = false;
                DWORD winErr = 0;
                while (!streamEnd) {
                    if (isCanceled()) break;
                    if (s.avail_in == 0 && remaining > 0) {
                        DWORD want = (DWORD)(remaining > inBuf.size() ? inBuf.size() : remaining);
                        DWORD got = 0;
                        if (!ReadFile(ar.file, inBuf.data(), want, &got, nullptr) || got == 0) {
                            corrupt = true;
                            break;
                        }
                        remaining -= got;
                        s.next_in = inBuf.data();
                        s.avail_in = got;
                    }
                    s.next_out = outBuf.data();
                    s.avail_out = (unsigned int)outBuf.size();
                    int r = mz_inflate(&s, MZ_NO_FLUSH);
                    DWORD produced = (DWORD)outBuf.size() - s.avail_out;
                    if (produced > 0) {
                        if (!WriteFileAll(out.h, outBuf.data(), produced)) {
                            ioFail = true; winErr = GetLastError(); break;
                        }
                        crc = (uint32_t)mz_crc32(crc, outBuf.data(), produced);
                        producedTotal += produced;
                        if (producedTotal > e.uncomp_size) { corrupt = true; break; }
                    }
                    if (r == MZ_STREAM_END) {
                        streamEnd = true;
                    } else if (r != MZ_OK) {
                        corrupt = true;
                        break;
                    } else if (produced == 0 && s.avail_in == 0 && remaining == 0) {
                        corrupt = true;
                        break;
                    }
                    uint64_t consumed = e.comp_size - remaining - s.avail_in;
                    postProgress(e.rel, compBase + consumed, false);
                }
                bool leftover = (remaining != 0 || s.avail_in != 0);
                mz_inflateEnd(&s);
                if (isCanceled()) { out.Close(); finishCanceled(); return 0; }
                if (ioFail) {
                    out.Close();
                    finishError(FormatStr(T(L"写入文件失败：%s\n%s", L"Failed to write file: %s\n%s"), e.full.c_str(), Win32ErrorText(winErr).c_str()));
                    return 0;
                }
                if (corrupt || !streamEnd || leftover || producedTotal != e.uncomp_size || crc != e.crc32) {
                    out.Close(); finishError(CorruptText()); return 0;
                }
            } else {
                // LZMA entry: 5 property bytes, then the stream. PE images were pre-filtered with
                // the x86 BCJ converter when the package was built, so undo that here.
                Byte propBytes[kLzmaPropsSize];
                if (!ReadFileAt(ar.file, ar.dataOffsetAbs + e.offset, propBytes, kLzmaPropsSize)) {
                    out.Close(); finishError(CorruptText()); return 0;
                }
                CLzmaDec dec;
                LzmaDec_Construct(&dec);
                DbgLog(L"lzma props=%02X%02X%02X%02X%02X offset=%llu", propBytes[0], propBytes[1], propBytes[2],
                       propBytes[3], propBytes[4], (unsigned long long)e.offset);
                if (LzmaDec_Allocate(&dec, propBytes, (unsigned)kLzmaPropsSize, &g_Alloc) != SZ_OK) {
                    out.Close(); finishError(CorruptText()); return 0;
                }
                LzmaDec_Init(&dec);

                const bool bcj = (e.flags == kEntryLzmaBcj);
                BcjFilter filter;
                filter.Init(false);
                std::vector<uint8_t> plain(inBuf.size() * 2 + 64);
                size_t carry = 0;

                const uint64_t streamSize = e.comp_size - kLzmaPropsSize;
                uint64_t remaining = streamSize;
                uint64_t producedTotal = 0;
                uint32_t crc = 0;
                size_t inLen = 0, inPos = 0;
                bool ioFail = false, corrupt = false, streamDone = false;
                DWORD winErr = 0;

                while (!streamDone) {
                    if (isCanceled()) break;
                    if (inLen == 0 && remaining > 0) {
                        DWORD want = (DWORD)(remaining > inBuf.size() ? inBuf.size() : remaining);
                        DWORD got = 0;
                        if (!ReadFile(ar.file, inBuf.data(), want, &got, nullptr) || got == 0) {
                            DbgLog(L"lzma read failed want=%lu got=%lu err=%lu", want, got, GetLastError());
                            corrupt = true;
                            break;
                        }
                        remaining -= got;
                        inLen = got;
                        inPos = 0;
                    }
                    SizeT destLen = (SizeT)outBuf.size();
                    SizeT srcLen = (SizeT)inLen;
                    ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
                    // Never ask for LZMA_FINISH_END here: with a bounded output buffer the SDK
                    // reports SZ_ERROR_DATA as soon as that buffer fills up mid-stream. The packer
                    // always writes an end marker, so LZMA_FINISH_ANY plus the status below is both
                    // correct and enough to notice a truncated entry.
                    SRes r = LzmaDec_DecodeToBuf(&dec, outBuf.data(), &destLen, inBuf.data() + inPos, &srcLen,
                                                 LZMA_FINISH_ANY, &status);
                    inPos += srcLen;
                    inLen -= srcLen;
                    if (r != SZ_OK) {
                        DbgLog(L"lzma decode r=%d srcLen=%llu destLen=%llu inLen=%llu first=%02X%02X%02X%02X",
                               (int)r, (unsigned long long)srcLen, (unsigned long long)destLen,
                               (unsigned long long)inLen, inBuf[0], inBuf[1], inBuf[2], inBuf[3]);
                        corrupt = true;
                        break;
                    }

                    if (destLen > 0) {
                        producedTotal += destLen;
                        if (producedTotal > e.uncomp_size) { corrupt = true; break; }
                        const size_t total = carry + destLen;
                        if (plain.size() < total) plain.resize(total);
                        memcpy(plain.data() + carry, outBuf.data(), destLen);
                        const size_t done = bcj ? filter.Convert(plain.data(), total) : total;
                        if (done > 0) {
                            if (!WriteFileAll(out.h, plain.data(), (DWORD)done)) {
                                ioFail = true; winErr = GetLastError(); break;
                            }
                            crc = (uint32_t)mz_crc32(crc, plain.data(), (unsigned)done);
                        }
                        if (done < total) memmove(plain.data(), plain.data() + done, total - done);
                        carry = total - done;
                    }
                    if (status == LZMA_STATUS_FINISHED_WITH_MARK) {
                        streamDone = true;
                    } else if (destLen == 0 && srcLen == 0) {
                        // Nothing was consumed and nothing came out: truncated or bogus stream.
                        corrupt = true;
                        break;
                    }
                    const uint64_t consumed = kLzmaPropsSize + (streamSize - remaining) - (inLen - inPos);
                    postProgress(e.rel, compBase + consumed, false);
                }
                // Whatever the filter could not decide on at the very end was stored untouched.
                if (!ioFail && !corrupt && streamDone && carry > 0) {
                    if (!WriteFileAll(out.h, plain.data(), (DWORD)carry)) {
                        ioFail = true; winErr = GetLastError();
                    } else {
                        crc = (uint32_t)mz_crc32(crc, plain.data(), (unsigned)carry);
                    }
                    carry = 0;
                }
                LzmaDec_Free(&dec, &g_Alloc);
                if (isCanceled()) { out.Close(); finishCanceled(); return 0; }
                if (ioFail) {
                    out.Close();
                    finishError(FormatStr(T(L"写入文件失败：%s\n%s", L"Failed to write file: %s\n%s"), e.full.c_str(), Win32ErrorText(winErr).c_str()));
                    return 0;
                }
                if (corrupt || !streamDone || producedTotal != e.uncomp_size || crc != e.crc32) {
                    DbgLog(L"lzma FAIL file=%s flags=%u comp=%llu uncomp=%llu produced=%llu crc=%08X want=%08X corrupt=%d done=%d carry=%llu",
                           e.rel.c_str(), (unsigned)e.flags, (unsigned long long)e.comp_size,
                           (unsigned long long)e.uncomp_size, (unsigned long long)producedTotal,
                           crc, e.crc32, (int)corrupt, (int)streamDone, (unsigned long long)carry);
                    out.Close(); finishError(CorruptText()); return 0;
                }
            }
        }

        if (e.mtime != 0) {
            FILETIME ft;
            ft.dwLowDateTime = (DWORD)(e.mtime & 0xFFFFFFFFull);
            ft.dwHighDateTime = (DWORD)(e.mtime >> 32);
            SetFileTime(out.h, nullptr, nullptr, &ft);
        }
        out.Close();
        RestoreAttributes(e.full, e.attributes);
        if (ar.hideFiles) MarkHidden(e.full);
        compBase += e.comp_size;
        ++filesDone;
        postProgress(e.rel, compBase, false);
    }

    if (isCanceled()) { finishCanceled(); return 0; }

    // Folder attributes and timestamps are put back last, deepest entries first: creating a file
    // inside a folder bumps that folder's timestamp, so this has to happen once everything is
    // written, and a folder that comes back read-only should be read-only only when it is complete.
    for (auto it = ar.entries.rbegin(); it != ar.entries.rend(); ++it) {
        if (!it->is_dir) continue;
        RestoreAttributes(it->full, it->attributes);
        if (it->mtime == 0) continue;
        HANDLE h = CreateFileW(MakeLongPath(it->full).c_str(), FILE_WRITE_ATTRIBUTES,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            FILETIME ft;
            ft.dwLowDateTime = (DWORD)(it->mtime & 0xFFFFFFFFull);
            ft.dwHighDateTime = (DWORD)(it->mtime >> 32);
            SetFileTime(h, nullptr, nullptr, &ft);
            CloseHandle(h);
        }
    }

    // Hiding the top folder keeps the package out of sight in Explorer; Windows never enforces the
    // attribute on paths, so the program still finds its own files.
    if (ar.hideDir) MarkHidden(ar.targetDir);

    // Shortcuts are made last, once every file is in place: a link that exists while its target
    // does not yet would fail if the user clicked it during extraction.
    if (ar.desktopShortcut) MakeShortcutFor(*app, CSIDL_DESKTOPDIRECTORY);
    if (ar.startMenuShortcut) MakeShortcutFor(*app, CSIDL_PROGRAMS);

    postProgress(L"", ar.totalComp, true);
    PostMessageW(app->hwnd, WM_APP_DONE, 0, 0);
    return 0;
}

// ---------------------------------------------------------------------------
// UI logic
// ---------------------------------------------------------------------------

void ResizeForState(SfxApp& app);

void StartExtraction(SfxApp& app) {
    if (app.thread) { WaitForSingleObject(app.thread, INFINITE); CloseHandle(app.thread); app.thread = nullptr; }
    app.cancel.store(false);
    app.permille = 0;
    app.filesDone = 0;
    app.filesTotal = app.ar.fileCount;
    app.doneComp = 0;
    app.totalComp = app.ar.totalComp;
    app.currentFile.clear();
    app.errorText.clear();
    app.launchedDisplay.clear();
    app.createdFiles.clear();
    app.createdDirs.clear();
    app.createdLinks.clear();
    app.state = State::Extracting;
    app.thread = CreateThread(nullptr, 0, WorkerThread, &app, 0, nullptr);
    if (!app.thread) {
        app.state = State::Error;
        app.errorText = T(L"无法创建释放线程。", L"Could not start the extraction worker.");
        DbgLog(L"start extraction: CreateThread failed (%lu)", (unsigned long)GetLastError());
        FlushLog();
        MeasureErrorCard(app);
    }
    ResizeForState(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

bool LaunchProgram(SfxApp& app, std::wstring& err) {
    std::wstring exe = JoinPath(app.ar.targetDir, LaunchTarget(app.ar));
    if (!PathExists(exe) || IsDirectory(exe)) {
        err = FormatStr(T(L"释放已完成，但找不到要运行的程序：\n%s", L"Extraction completed, but the program to launch was not found:\n%s"), exe.c_str());
        DbgLog(L"launch: not found: %s", exe.c_str());
        FlushLog();
        return false;
    }
    std::wstring cwd = DirName(exe);
    std::wstring cmd = L"\"" + exe + L"\"";
    if (!app.ar.runArgs.empty()) cmd += L" " + app.ar.runArgs;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');
    BOOL ok = CreateProcessW(exe.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT, nullptr, cwd.c_str(), &si, &pi);
    if (!ok) {
        DWORD e = GetLastError();
        err = FormatStr(T(L"释放已完成，但无法启动程序：\n%s\n%s", L"Extraction completed, but the program could not be started:\n%s\n%s"),
                        exe.c_str(), Win32ErrorText(e).c_str());
        DbgLog(L"launch: CreateProcess failed (%lu): %s", (unsigned long)e, cmd.c_str());
        FlushLog();
        return false;
    }
    CloseHandle(pi.hThread);
    if (app.ar.deleteAfterRun) {
        // The package promised to leave nothing behind, so the handle stays open: a worker waits on
        // it and only then removes what was extracted.
        app.child = pi.hProcess;
    } else {
        CloseHandle(pi.hProcess);
    }
    app.launchedDisplay = LaunchTarget(app.ar);
    return true;
}

// Waits for the program the package started, then removes everything this run created. Runs on a
// thread of its own so the progress window keeps painting while the program is in use.
DWORD WINAPI CleanupThread(LPVOID param) {
    SfxApp* app = (SfxApp*)param;
    DisableRedirectionIfWow64();
    if (app->child) {
        WaitForSingleObject(app->child, INFINITE);
        CloseHandle(app->child);
        app->child = nullptr;
    }
    CleanupCreated(*app);
    PostMessageW(app->hwnd, WM_APP_CLEANED, 0, 0);
    return 0;
}

void BuildButtons(SfxApp& app) {
    app.buttons.clear();
    struct Spec { int id; std::wstring text; BtnKind kind; float w; };
    std::vector<Spec> specs;
    switch (app.state) {
    case State::Extracting:
        specs.push_back({ 1, T(L"取消", L"Cancel"), BtnKind::Secondary, 72.0f });
        break;
    case State::Done:
        specs.push_back({ 3, T(L"打开文件夹", L"Open folder"), BtnKind::Secondary, 112.0f });
        specs.push_back({ 6, T(L"完成", L"Finish"), BtnKind::Primary, 72.0f });
        break;
    case State::Launching:
        break;
    case State::Canceled:
        specs.push_back({ 2, T(L"关闭", L"Close"), BtnKind::Secondary, 72.0f });
        specs.push_back({ 4, T(L"重试", L"Retry"), BtnKind::Primary, 72.0f });
        break;
    case State::Error:
        specs.push_back({ 7, T(L"详情…", L"Details…"), BtnKind::Secondary, 76.0f });
        if (app.loaded) specs.push_back({ 4, T(L"重试", L"Retry"), BtnKind::Secondary, 72.0f });
        specs.push_back({ 2, T(L"关闭", L"Close"), BtnKind::Primary, 72.0f });
        break;
    case State::LaunchError:
        specs.push_back({ 7, T(L"详情…", L"Details…"), BtnKind::Secondary, 76.0f });
        specs.push_back({ 5, T(L"重试运行", L"Retry launch"), BtnKind::Secondary, 112.0f });
        specs.push_back({ 2, T(L"关闭", L"Close"), BtnKind::Primary, 72.0f });
        break;
    }
    const float gap = 8.0f;
    float totalW = 0.0f;
    for (auto& s : specs) totalW += s.w;
    if (!specs.empty()) totalW += gap * (float)(specs.size() - 1);
    float x = (float)kLogicalW - kPad - totalW;
    const float y = (float)ClientHeightFor(app) - kBottomPad - kBtnH;
    for (auto& s : specs) {
        Btn b;
        b.id = s.id; b.text = s.text; b.kind = s.kind; b.icon = BtnIcon::None;
        b.rect = RectF(x, y, s.w, kBtnH);
        app.buttons.push_back(b);
        x += s.w + gap;
    }
}

const Btn* FindBtn(const SfxApp& app, float x, float y) {
    for (auto& b : app.buttons) {
        if (x >= b.rect.X && x <= b.rect.X + b.rect.Width && y >= b.rect.Y && y <= b.rect.Y + b.rect.Height) return &b;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Confirmation dialog
//
// MessageBoxW draws with the system font and, on a Chinese Windows, keeps Chinese button labels
// even when the rest of the window is English. This dialog is drawn with the same palette and
// fonts as the main window so a package looks the same on every system.
// ---------------------------------------------------------------------------

constexpr int kConfirmW = 404;
constexpr int kConfirmH = 184;

struct ConfirmCtx {
    SfxApp* app = nullptr;
    HWND hwnd = nullptr;
    std::wstring headline;
    std::wstring body;
    std::wstring okText;
    std::wstring cancelText;
    float scale = 1.0f;
    Fonts fonts;
    BackBuffer bb;
    int hover = 0;
    int pressed = 0;
    bool done = false;
    bool result = false;
    // Destructive prompts answer "no" to Enter, like the old MB_DEFBUTTON2 message boxes did, so a
    // stray key press can never wipe out a half-finished extraction.
    bool enterIsOk = true;
    // Filled in by LayoutConfirmButtons: button labels differ in width per language ("Yes" vs "确定",
    // "Keep extracting" vs "继续释放"), so a fixed 74px box would clip the long ones.
    RectF okRect = RectF(232.0f, 118.0f, 74.0f, 38.0f);
    RectF cancelRect = RectF(306.0f, 118.0f, 74.0f, 38.0f);

    RectF OkRect() const { return okRect; }
    RectF CancelRect() const { return cancelRect; }
};

void LayoutConfirmButtons(ConfirmCtx& c) {
    HDC screen = GetDC(nullptr);
    if (!screen) return;
    {
        Graphics g(screen);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
        StringFormat mf(StringFormat::GenericTypographic());
        auto width = [&](const std::wstring& s) -> float {
            if (s.empty()) return 0.0f;
            RectF box;
            g.MeasureString(s.c_str(), (INT)s.size(), c.fonts.button, PointF(0.0f, 0.0f), &mf, &box);
            return box.Width;
        };
        // 30px of side padding, 76px minimum so a two-letter label still reads as a real button.
        float wc = width(c.cancelText) + 30.0f;
        float wo = width(c.okText) + 30.0f;
        if (wc < 76.0f) wc = 76.0f;
        if (wo < 76.0f) wo = 76.0f;
        wc = (float)(int)(wc + 1.0f);
        wo = (float)(int)(wo + 1.0f);
        const float y = 118.0f, h = 38.0f, gap = 10.0f, margin = 24.0f;
        c.cancelRect = RectF((float)kConfirmW - margin - wc, y, wc, h);
        c.okRect = RectF(c.cancelRect.X - gap - wo, y, wo, h);
    }
    ReleaseDC(nullptr, screen);
}

int ConfirmHit(ConfirmCtx& c, float x, float y) {
    RectF ok = c.OkRect(), cancel = c.CancelRect();
    if (x >= cancel.X && x <= cancel.X + cancel.Width && y >= cancel.Y && y <= cancel.Y + cancel.Height) return 2;
    if (x >= ok.X && x <= ok.X + ok.Width && y >= ok.Y && y <= ok.Y + ok.Height) return 1;
    return 0;
}

void PaintConfirm(ConfirmCtx& c, HDC hdc, int W, int H) {
    c.bb.Ensure(hdc, W, H);
    if (!c.bb.hdc) return;
    Graphics g(c.bb.hdc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.ScaleTransform(c.scale, c.scale);

    SolidBrush card(kWhite);
    g.FillRectangle(&card, 0.0f, 0.0f, (float)kConfirmW, (float)kConfirmH);
    Pen edge(kBorderStrong, 1.0f);
    g.DrawRectangle(&edge, 0.5f, 0.5f, (float)kConfirmW - 1.0f, (float)kConfirmH - 1.0f);

    DrawText(g, c.headline, 24.0f, 22.0f, (float)kConfirmW - 48.0f, 24.0f, c.fonts.title, kText,
             HAlign::Left, VAlign::Middle, true);
    DrawTextWrapped(g, c.body, 24.0f, 54.0f, (float)kConfirmW - 48.0f, 52.0f, c.fonts.status, kTextSecondary);

    struct Item { int id; RectF r; const std::wstring* text; bool primary; };
    RectF ok = c.OkRect(), cancel = c.CancelRect();
    Item items[2] = {
        { 2, cancel, &c.cancelText, false },
        { 1, ok, &c.okText, true },
    };
    for (auto& it : items) {
        const bool hover = c.hover == it.id;
        const bool pressed = c.pressed == it.id && hover;
        const float dy = pressed ? 1.0f : 0.0f;
        RectF r(it.r.X, it.r.Y + dy, it.r.Width, it.r.Height);
        if (it.primary) {
            SolidBrush fb(pressed ? kAccentPressed : (hover ? kAccentHover : kAccent));
            FillRoundRect(g, r.X, r.Y, r.Width, r.Height, 8.0f, fb);
            DrawText(g, *it.text, r.X, r.Y, r.Width, r.Height, c.fonts.button, kWhite,
                     HAlign::Center, VAlign::Middle, true);
        } else {
            SolidBrush fb(pressed ? Color(255, 244, 246, 250) : kWhite);
            FillRoundRect(g, r.X, r.Y, r.Width, r.Height, 8.0f, fb);
            Pen border(hover ? Color(255, 170, 184, 206) : kBorderStrong, 1.0f);
            DrawRoundRect(g, r.X + 0.5f, r.Y + 0.5f, r.Width - 1.0f, r.Height - 1.0f, 8.0f, border);
            DrawText(g, *it.text, r.X, r.Y, r.Width, r.Height, c.fonts.button, Color(255, 40, 52, 74),
                     HAlign::Center, VAlign::Middle, true);
        }
    }

    BitBlt(hdc, 0, 0, W, H, c.bb.hdc, 0, 0, SRCCOPY);
}

LRESULT CALLBACK ConfirmProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    ConfirmCtx* c = (ConfirmCtx*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
        c = (ConfirmCtx*)cs->lpCreateParams;
        c->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)c);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (c) {
            RECT rc; GetClientRect(hwnd, &rc);
            PaintConfirm(*c, hdc, rc.right - rc.left, rc.bottom - rc.top);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEMOVE: {
        if (!c) break;
        float x = (float)GET_X_LPARAM(lp) / c->scale, y = (float)GET_Y_LPARAM(lp) / c->scale;
        int id = ConfirmHit(*c, x, y);
        if (id != c->hover) { c->hover = id; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    }
    case WM_SETCURSOR:
        if (c && LOWORD(lp) == HTCLIENT) {
            POINT pt; GetCursorPos(&pt); ScreenToClient(hwnd, &pt);
            if (ConfirmHit(*c, (float)pt.x / c->scale, (float)pt.y / c->scale)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDOWN: {
        if (!c) break;
        int id = ConfirmHit(*c, (float)GET_X_LPARAM(lp) / c->scale, (float)GET_Y_LPARAM(lp) / c->scale);
        if (id) { c->pressed = id; SetCapture(hwnd); InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (!c) break;
        int id = ConfirmHit(*c, (float)GET_X_LPARAM(lp) / c->scale, (float)GET_Y_LPARAM(lp) / c->scale);
        int pressed = c->pressed;
        c->pressed = 0;
        if (GetCapture() == hwnd) ReleaseCapture();
        if (id && id == pressed) {
            c->result = (id == 1);
            c->done = true;
            DestroyWindow(hwnd);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN:
        if (c && (wp == VK_ESCAPE || wp == VK_RETURN)) {
            c->result = (wp == VK_RETURN && c->enterIsOk);
            c->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_CLOSE:
        if (c) { c->result = false; c->done = true; }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (c) c->done = true;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Runs the dialog modally: the owner is disabled and a nested message loop pumps until the user
// answers, so no other part of the UI can change the state under the dialog.
bool AskConfirm(SfxApp& app, const std::wstring& headline, const std::wstring& body,
                const std::wstring& okText, const std::wstring& cancelText, bool enterIsOk = true) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = ConfirmProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"FolderPackConfirmClass";
        RegisterClassExW(&wc);
        registered = true;
    }

    ConfirmCtx c;
    c.app = &app;
    c.headline = headline;
    c.body = body;
    c.okText = okText;
    c.cancelText = cancelText;
    c.enterIsOk = enterIsOk;
    c.scale = app.scale;
    c.fonts.Create(app.lang);
    LayoutConfirmButtons(c);

    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    RECT rc{ 0, 0, (LONG)(kConfirmW * c.scale + 0.5f), (LONG)(kConfirmH * c.scale + 0.5f) };
    AdjustWindowRectEx(&rc, style, FALSE, WS_EX_DLGMODALFRAME);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;

    RECT own{};
    GetWindowRect(app.hwnd, &own);
    int x = own.left + ((own.right - own.left) - w) / 2;
    int y = own.top + ((own.bottom - own.top) - h) / 3;

    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"FolderPackConfirmClass", app.ar.displayName.c_str(),
                                style, x, y, w, h, app.hwnd, nullptr, GetModuleHandleW(nullptr), &c);
    if (!hwnd) return false;
    ApplyWindowChrome(hwnd, true, true);
    SetWindowTextW(hwnd, app.ar.displayName.c_str());

    EnableWindow(app.hwnd, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    UpdateWindow(hwnd);

    ui::PumpUntil(&c.done);
    if (IsWindow(hwnd)) DestroyWindow(hwnd);
    EnableWindow(app.hwnd, TRUE);
    SetForegroundWindow(app.hwnd);
    return c.result;
}

// ---------------------------------------------------------------------------
// Failure details
//
// A failed package says one short sentence in its card - there is no room for paths and no way to
// select text in a GDI+ canvas. Everything a person needs to report the problem lives in this
// dialog instead: the message, what the package was doing, and the buffered log. The field is a
// real read-only EDIT, so selection, scrolling, Ctrl+A and Ctrl+C are the system's own; the Copy
// button just saves the user from having to select anything first.
// ---------------------------------------------------------------------------

constexpr int kDetailsW = 520;
constexpr int kDetailsH = 372;
constexpr float kDetailsPad = 24.0f;
constexpr float kDetailsFrameY = 74.0f;
constexpr float kDetailsFrameW = (float)kDetailsW - kDetailsPad * 2.0f;
constexpr float kDetailsFrameH = 226.0f;
constexpr float kDetailsInset = 8.0f;
constexpr UINT_PTR kCopyTimerId = 1;
constexpr UINT kCopyRevertMs = 1800;

const wchar_t* ArchName() { return sizeof(void*) == 8 ? L"x64" : L"x86"; }

// RtlGetVersion tells the truth; GetVersionEx would claim 6.2 on anything newer than Windows 8.1
// unless the binary happens to carry a compatibility manifest for the newer systems.
std::wstring OsDescription() {
    typedef LONG (WINAPI* RtlGetVersionFn)(OSVERSIONINFOW*);
    OSVERSIONINFOW vi{};
    vi.dwOSVersionInfoSize = sizeof(vi);
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    // GetProcAddress hands back a generic FARPROC; the hop through void* is what keeps
    // -Wcast-function-type quiet about a call whose signature we know and the compiler cannot.
    FARPROC proc = nt ? GetProcAddress(nt, "RtlGetVersion") : nullptr;
    RtlGetVersionFn fn = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void*>(proc));
    if (!fn || fn(&vi) != 0) return ArchName();
    const wchar_t* name = L"Windows";
    if (vi.dwMajorVersion == 10) name = vi.dwBuildNumber >= 22000 ? L"Windows 11" : L"Windows 10";
    else if (vi.dwMajorVersion == 6 && vi.dwMinorVersion == 3) name = L"Windows 8.1";
    else if (vi.dwMajorVersion == 6 && vi.dwMinorVersion == 2) name = L"Windows 8";
    else if (vi.dwMajorVersion == 6 && vi.dwMinorVersion == 1) name = L"Windows 7";
    return FormatStr(L"%s (%lu.%lu.%lu) %s", name, (unsigned long)vi.dwMajorVersion,
                     (unsigned long)vi.dwMinorVersion, (unsigned long)vi.dwBuildNumber, ArchName());
}

const wchar_t* StateName(State st) {
    switch (st) {
    case State::Extracting: return L"Extracting";
    case State::Done: return L"Done";
    case State::Launching: return L"Launching";
    case State::Canceled: return L"Canceled";
    case State::Error: return L"Error";
    case State::LaunchError: return L"Launch error";
    }
    return L"?";
}

// %TEMP% is handed to us in 8.3 form on some machines ("C:\Users\ZHANGH~1\..."), and a report full
// of tilde paths is hard to check by eye. Best effort: anything that does not resolve is printed as
// it came, because a diagnostic that hides a path is worse than one that shows a short one.
std::wstring LongPath(const std::wstring& path) {
    if (path.empty()) return path;
    const DWORD need = GetLongPathNameW(path.c_str(), nullptr, 0);
    if (need <= 1) return path;
    std::wstring out(need, L'\0');
    const DWORD got = GetLongPathNameW(path.c_str(), &out[0], need);
    if (got == 0 || got >= need) return path;
    out.resize(got);
    return out;
}

// Plain text, ASCII labels: it is meant to be pasted into a bug report, where a Chinese label would
// only make the report harder to read for whoever receives it.
std::wstring BuildDiagnosticText(const SfxApp& app) {
    StampStart();
    const Archive& ar = app.ar;
    std::wstring s;
    s += L"FolderPack SFX - diagnostics\n";
    s += std::wstring(36, L'=') + L"\n";
    auto field = [&s](const wchar_t* key, const std::wstring& value) {
        s += FormatStr(L"%s: %s\n", key, value.c_str());
    };
    field(L"Package", ar.displayName.empty() ? L"FolderPack" : ar.displayName);
    field(L"Executable", LongPath(GetExePath()));
    field(L"Target", LongPath(ar.targetDir));
    field(L"Windows", OsDescription());
    field(L"Language", app.lang == UiLang::Zh ? L"Chinese (Simplified)" : L"English");
    field(L"Started", FormatStr(L"%04d-%02d-%02d %02d:%02d:%02d", (int)g_startTime.wYear,
                                (int)g_startTime.wMonth, (int)g_startTime.wDay, (int)g_startTime.wHour,
                                (int)g_startTime.wMinute, (int)g_startTime.wSecond));
    field(L"State", StateName(app.state));
    if (app.loaded) {
        field(L"Archive", FormatStr(L"FPK1 v%d, %s, %d files, %s -> %s", (int)kFormatVersion,
                                    ar.solid ? L"solid" : L"per file", ar.fileCount,
                                    FormatBytes(ar.totalRaw).c_str(), FormatBytes(ar.totalComp).c_str()));
    }
    field(L"Log file", LogPath().empty() ? L"(not written)" : LongPath(LogPath()));
    s += std::wstring(36, L'-') + L"\n";
    s += L"Message:\n";
    s += app.errorText;
    s += L"\n\nLog:\n";
    if (g_logLines.empty()) {
        s += L"(empty)\n";
    } else {
        for (const std::string& line : g_logLines) {
            s += Utf8ToWide(line);
            s += L"\n";
        }
    }
    // An EDIT only breaks lines on CRLF, and the message inside `s` carries bare newlines from the
    // format strings. Normalising here keeps both the field and the clipboard text consistent.
    std::wstring out;
    out.reserve(s.size() + 64);
    for (wchar_t ch : s) {
        if (ch == L'\n') out += L"\r\n";
        else if (ch != L'\r') out += ch;
    }
    return out;
}

bool CopyText(HWND owner, const std::wstring& text) {
    if (!OpenClipboard(owner)) return false;
    bool ok = false;
    if (EmptyClipboard()) {
        const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (mem) {
            void* dst = GlobalLock(mem);
            if (dst) {
                memcpy(dst, text.c_str(), bytes);
                GlobalUnlock(mem);
                if (SetClipboardData(CF_UNICODETEXT, mem)) ok = true;
                else GlobalFree(mem);
            } else {
                GlobalFree(mem);
            }
        }
    }
    CloseClipboard();
    return ok;
}

struct DetailsCtx {
    SfxApp* app = nullptr;
    HWND hwnd = nullptr;
    HWND edit = nullptr;
    HFONT editFont = nullptr;
    HBRUSH fieldBrush = nullptr;
    std::wstring headline;
    std::wstring hint;
    std::wstring body;
    float scale = 1.0f;
    Fonts fonts;
    BackBuffer bb;
    int hover = 0;
    int pressed = 0;
    bool copied = false;
    bool done = false;

    RectF CopyRect() const {
        return RectF((float)kDetailsW - kDetailsPad - 72.0f - 10.0f - 88.0f, 322.0f, 88.0f, 34.0f);
    }
    RectF CloseRect() const {
        return RectF((float)kDetailsW - kDetailsPad - 72.0f, 322.0f, 72.0f, 34.0f);
    }
    RectF EditRect() const {
        return RectF(kDetailsPad + kDetailsInset, kDetailsFrameY + kDetailsInset,
                     kDetailsFrameW - kDetailsInset * 2.0f, kDetailsFrameH - kDetailsInset * 2.0f);
    }
    ~DetailsCtx() {
        if (fieldBrush) DeleteObject(fieldBrush);
        if (editFont) DeleteObject(editFont);
    }
};

int DetailsHit(const DetailsCtx& d, float x, float y) {
    RectF copy = d.CopyRect(), close = d.CloseRect();
    if (x >= close.X && x <= close.X + close.Width && y >= close.Y && y <= close.Y + close.Height) return 2;
    if (x >= copy.X && x <= copy.X + copy.Width && y >= copy.Y && y <= copy.Y + copy.Height) return 1;
    return 0;
}

void PaintDetails(DetailsCtx& d, HDC hdc, int W, int H) {
    d.bb.Ensure(hdc, W, H);
    if (!d.bb.hdc) return;
    Graphics g(d.bb.hdc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.ScaleTransform(d.scale, d.scale);

    SolidBrush card(kWhite);
    g.FillRectangle(&card, 0.0f, 0.0f, (float)kDetailsW, (float)kDetailsH);
    Pen edge(kBorderStrong, 1.0f);
    g.DrawRectangle(&edge, 0.5f, 0.5f, (float)kDetailsW - 1.0f, (float)kDetailsH - 1.0f);

    DrawText(g, d.headline, kDetailsPad, 18.0f, kDetailsFrameW, 26.0f, d.fonts.title, kText,
             HAlign::Left, VAlign::Middle, true);
    DrawText(g, d.hint, kDetailsPad, 46.0f, kDetailsFrameW, 18.0f, d.fonts.small, kTextMuted,
             HAlign::Left, VAlign::Middle, true);

    // The frame belongs to us, the text to the child edit control inside it.
    SolidBrush fieldBg(kWhite);
    FillRoundRect(g, kDetailsPad, kDetailsFrameY, kDetailsFrameW, kDetailsFrameH, 8.0f, fieldBg);
    Pen fieldEdge(kBorderStrong, 1.0f);
    DrawRoundRect(g, kDetailsPad + 0.5f, kDetailsFrameY + 0.5f, kDetailsFrameW - 1.0f,
                  kDetailsFrameH - 1.0f, 8.0f, fieldEdge);

    struct Item { int id; RectF r; std::wstring text; bool primary; };
    Item items[2] = {
        { 1, d.CopyRect(), d.copied ? T(L"已复制", L"Copied") : T(L"复制", L"Copy"), true },
        { 2, d.CloseRect(), T(L"关闭", L"Close"), false },
    };
    for (auto& it : items) {
        const bool hover = d.hover == it.id;
        const bool pressed = d.pressed == it.id && hover;
        const float dy = pressed ? 1.0f : 0.0f;
        RectF r(it.r.X, it.r.Y + dy, it.r.Width, it.r.Height);
        if (it.primary) {
            SolidBrush fb(pressed ? kAccentPressed : (hover ? kAccentHover : kAccent));
            FillRoundRect(g, r.X, r.Y, r.Width, r.Height, 8.0f, fb);
            DrawText(g, it.text, r.X, r.Y, r.Width, r.Height, d.fonts.button, kWhite,
                     HAlign::Center, VAlign::Middle, true);
        } else {
            SolidBrush fb(pressed ? Color(255, 244, 246, 250) : kWhite);
            FillRoundRect(g, r.X, r.Y, r.Width, r.Height, 8.0f, fb);
            Pen border(hover ? Color(255, 170, 184, 206) : kBorderStrong, 1.0f);
            DrawRoundRect(g, r.X + 0.5f, r.Y + 0.5f, r.Width - 1.0f, r.Height - 1.0f, 8.0f, border);
            DrawText(g, it.text, r.X, r.Y, r.Width, r.Height, d.fonts.button, Color(255, 40, 52, 74),
                     HAlign::Center, VAlign::Middle, true);
        }
    }

    BitBlt(hdc, 0, 0, W, H, d.bb.hdc, 0, 0, SRCCOPY);
}

LRESULT CALLBACK DetailsProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    DetailsCtx* d = (DetailsCtx*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
        d = (DetailsCtx*)cs->lpCreateParams;
        d->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)d);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (d) {
            RECT rc; GetClientRect(hwnd, &rc);
            PaintDetails(*d, hdc, rc.right - rc.left, rc.bottom - rc.top);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    // A read-only edit asks the parent for its colours through WM_CTLCOLORSTATIC.
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
        if (d && d->fieldBrush && (HWND)lp == d->edit) {
            SetTextColor((HDC)wp, RGB(kText.GetR(), kText.GetG(), kText.GetB()));
            SetBkColor((HDC)wp, RGB(255, 255, 255));
            return (LRESULT)d->fieldBrush;
        }
        break;
    case WM_MOUSEMOVE: {
        if (!d) break;
        float x = (float)GET_X_LPARAM(lp) / d->scale, y = (float)GET_Y_LPARAM(lp) / d->scale;
        int id = DetailsHit(*d, x, y);
        if (id != d->hover) { d->hover = id; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    }
    case WM_SETCURSOR:
        if (d && LOWORD(lp) == HTCLIENT) {
            POINT pt; GetCursorPos(&pt); ScreenToClient(hwnd, &pt);
            if (DetailsHit(*d, (float)pt.x / d->scale, (float)pt.y / d->scale)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDOWN: {
        if (!d) break;
        int id = DetailsHit(*d, (float)GET_X_LPARAM(lp) / d->scale, (float)GET_Y_LPARAM(lp) / d->scale);
        if (id) { d->pressed = id; SetCapture(hwnd); InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (!d) break;
        int id = DetailsHit(*d, (float)GET_X_LPARAM(lp) / d->scale, (float)GET_Y_LPARAM(lp) / d->scale);
        int pressed = d->pressed;
        d->pressed = 0;
        if (GetCapture() == hwnd) ReleaseCapture();
        if (id && id == pressed) {
            if (id == 1) {
                // Relabel rather than toast: there is nowhere to put a timed message, and the new
                // label is the confirmation. It flips back on a timer so a second copy reads the
                // same as the first one did.
                d->copied = CopyText(hwnd, d->body);
                if (d->copied) SetTimer(hwnd, kCopyTimerId, kCopyRevertMs, nullptr);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            d->done = true;
            DestroyWindow(hwnd);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_TIMER:
        if (d && wp == kCopyTimerId) {
            KillTimer(hwnd, kCopyTimerId);
            d->copied = false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_CLOSE:
        if (d) d->done = true;
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (d) d->done = true;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Modal, like AskConfirm: the card behind it is disabled, so the state cannot change under the
// dialog and the log it is showing stays the log of the failure that is on screen.
void ShowDetails(SfxApp& app) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DetailsProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"FolderPackDetailsClass";
        RegisterClassExW(&wc);
        registered = true;
    }

    DetailsCtx d;
    d.app = &app;
    d.headline = T(L"错误详情", L"Error details");
    d.hint = T(L"以下内容包含诊断日志，可直接复制后反馈。",
               L"Copy this and send it to the publisher - it includes the diagnostic log.");
    d.body = BuildDiagnosticText(app);
    d.scale = app.scale;
    d.fonts.Create(app.lang);
    d.fieldBrush = CreateSolidBrush(RGB(255, 255, 255));
    d.editFont = MakeEditFont(app.lang, 11.0f, app.scale);

    const wchar_t* name = app.ar.displayName.empty() ? L"FolderPack" : app.ar.displayName.c_str();
    const std::wstring title = FormatStr(L"%s - %s", name, d.headline.c_str());

    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    RECT rc{ 0, 0, (LONG)(kDetailsW * d.scale + 0.5f), (LONG)(kDetailsH * d.scale + 0.5f) };
    AdjustWindowRectEx(&rc, style, FALSE, WS_EX_DLGMODALFRAME);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;

    RECT own{};
    GetWindowRect(app.hwnd, &own);
    int x = own.left + ((own.right - own.left) - w) / 2;
    int y = own.top + ((own.bottom - own.top) - h) / 3;
    // The dialog is wider than the card, so centring on it can push the dialog off a screen whose
    // edge the card is already touching.
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    if (x + w > wa.right) x = wa.right - w;
    if (y + h > wa.bottom) y = wa.bottom - h;
    if (x < wa.left) x = wa.left;
    if (y < wa.top) y = wa.top;

    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"FolderPackDetailsClass", title.c_str(),
                                style | WS_CLIPCHILDREN, x, y, w, h, app.hwnd, nullptr,
                                GetModuleHandleW(nullptr), &d);
    if (!hwnd) return;
    ApplyWindowChrome(hwnd, true, true);
    SetWindowTextW(hwnd, title.c_str());

    const RectF er = d.EditRect();
    d.edit = CreateWindowExW(0, L"EDIT", nullptr,
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_MULTILINE | ES_READONLY |
                             ES_AUTOVSCROLL | WS_VSCROLL,
                             (int)(er.X * d.scale + 0.5f), (int)(er.Y * d.scale + 0.5f),
                             (int)(er.Width * d.scale + 0.5f), (int)(er.Height * d.scale + 0.5f),
                             hwnd, (HMENU)(INT_PTR)101, GetModuleHandleW(nullptr), nullptr);
    if (d.edit) {
        SendMessageW(d.edit, WM_SETFONT, (WPARAM)d.editFont, TRUE);
        SendMessageW(d.edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(4, 4));
        SetWindowTextW(d.edit, d.body.c_str());
    }

    EnableWindow(app.hwnd, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    if (d.edit) SetFocus(d.edit);  // Ctrl+A / Ctrl+C work immediately
    UpdateWindow(hwnd);

    MSG msg;
    while (!d.done && ui::NextMessage(msg)) {
        // The field owns the keyboard, so Esc and Enter are filtered here instead of in a window
        // procedure that would never see them.
        if (msg.message == WM_KEYDOWN && (msg.hwnd == d.edit || msg.hwnd == hwnd) &&
            (msg.wParam == VK_ESCAPE || msg.wParam == VK_RETURN)) {
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (IsWindow(hwnd)) DestroyWindow(hwnd);
    EnableWindow(app.hwnd, TRUE);
    SetForegroundWindow(app.hwnd);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void OnButton(SfxApp& app, int id) {
    switch (id) {
    case 1: // Cancel extraction
        // The confirmation box runs a modal loop, so extraction can finish while it is open: the
        // worker may be gone by the time the user answers. Re-check the state instead of forcing
        // the UI back to "extracting", which would leave it stuck without any buttons.
        if (app.state != State::Extracting || app.cancel.load()) break;
        if (AskConfirm(app, T(L"取消释放？", L"Cancel extraction?"),
                       T(L"本次新释放的文件将被清理，原有文件不受影响。",
                         L"Files created during this run will be removed. Existing files are left untouched."),
                       T(L"确定", L"Yes"), T(L"取消", L"No"), false)) {
            if (app.state == State::Extracting && app.thread) {
                app.cancel.store(true);
                InvalidateRect(app.hwnd, nullptr, FALSE);
            }
        }
        break;
    case 2: // Close
        PostMessageW(app.hwnd, WM_CLOSE, 0, 0);
        break;
    case 3: // Open folder
        if (!app.ar.targetDir.empty()) {
            ShellExecuteW(app.hwnd, L"open", app.ar.targetDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        break;
    case 4: // Retry extraction
        if (app.loaded) StartExtraction(app);
        break;
    case 5: { // Retry launch
        std::wstring err;
        if (LaunchProgram(app, err)) {
            app.state = State::Launching;
            app.errorText.clear();
            SetTimer(app.hwnd, kTimerClose, 700, nullptr);
        } else {
            app.state = State::LaunchError;
            app.errorText = err;
            MeasureErrorCard(app);
        }
        ResizeForState(app);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        break;
    }
    case 6: // Finish
        PostMessageW(app.hwnd, WM_CLOSE, 0, 0);
        break;
    case 7: // Failure details
        ShowDetails(app);
        break;
    }
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

void DrawButton(Graphics& g, SfxApp& app, const Btn& b) {
    const bool hover = app.hoverBtn == b.id;
    const bool pressed = app.pressedBtn == b.id && hover;
    const float rad = 8.0f;
    const float dy = pressed ? 1.0f : 0.0f;
    const RectF r(b.rect.X, b.rect.Y + dy, b.rect.Width, b.rect.Height);

    if (b.kind == BtnKind::Primary) {
        SolidBrush fb(pressed ? kAccentPressed : (hover ? kAccentHover : kAccent));
        FillRoundRect(g, r.X, r.Y, r.Width, r.Height, rad, fb);
        DrawText(g, b.text, r.X, r.Y, r.Width, r.Height, app.fonts.button, kWhite,
                 HAlign::Center, VAlign::Middle, true);
    } else {
        SolidBrush fb(pressed ? Color(255, 244, 246, 250) : kWhite);
        FillRoundRect(g, r.X, r.Y, r.Width, r.Height, rad, fb);
        Pen border(hover ? Color(255, 170, 184, 206) : kBorderStrong, 1.0f);
        DrawRoundRect(g, r.X + 0.5f, r.Y + 0.5f, r.Width - 1.0f, r.Height - 1.0f, rad, border);
        DrawText(g, b.text, r.X, r.Y, r.Width, r.Height, app.fonts.button, Color(255, 40, 52, 74),
                 HAlign::Center, VAlign::Middle, true);
    }
}

// Loads the icon that lives in this executable's own resources. After packing, those resources
// have been replaced by the ones of the program configured to run after extraction, so the
// window shows the inherited icon.
void LoadAppIcon(SfxApp& app) {
    delete app.appIcon;
    app.appIcon = nullptr;
    int px = (int)(kIconSize * app.scale + 0.5f);
    if (px < 16) px = 16;
    HICON hi = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, px, px, LR_DEFAULTCOLOR);
    if (!hi) return;
    app.appIcon = Bitmap::FromHICON(hi);
    DestroyIcon(hi);
}

void PaintSfx(SfxApp& app, HDC hdc, int W, int H) {
    app.bb.Ensure(hdc, W, H);
    if (!app.bb.hdc) return;
    Graphics g(app.bb.hdc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.ScaleTransform(app.scale, app.scale);

    const float Wf = (float)kLogicalW;
    const float Hf = (float)ClientHeightFor(app);

    // Flat white canvas with a hairline border: the whole point of the minimal layout. The border
    // follows the corner radius the system clips us with, so the card reads as one rounded shape
    // on Windows 11 and still looks deliberate on Windows 10 (where nothing is clipped).
    SolidBrush bg(kWhite);
    g.FillRectangle(&bg, 0.0f, 0.0f, Wf, Hf);
    Pen edge(kBorder, 1.0f);
    DrawRoundRect(g, 0.5f, 0.5f, Wf - 1.0f, Hf - 1.0f, 9.0f, edge);

    // ---- Row 1: inherited icon + package name on the left, percentage on the right ----
    const float pctW = 58.0f;
    const float nameX = kPad + kIconSize + 10.0f;
    const float nameW = Wf - nameX - kPad - pctW;
    if (app.appIcon) {
        g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        g.DrawImage(app.appIcon, RectF(kPad, 12.0f, kIconSize, kIconSize));
        g.SetInterpolationMode(InterpolationModeDefault);
    } else {
        DrawPackageGlyph(g, RectF(kPad, 12.0f, kIconSize, kIconSize), kAccent, Color(255, 245, 158, 11));
    }
    DrawText(g, app.ar.displayName.empty() ? L"FolderPack" : app.ar.displayName,
             nameX, 10.0f, nameW, 22.0f, app.fonts.name, kText, HAlign::Left, VAlign::Middle, true);

    std::wstring pct;
    Color pctColor = kAccent;
    switch (app.state) {
    case State::Extracting:
        pct = FormatStr(L"%d%%", app.permille / 10);
        break;
    case State::Done:
    case State::Launching:
        pct = L"100%";
        pctColor = kSuccessDark;
        break;
    default:
        break;
    }
    if (!pct.empty()) {
        DrawText(g, pct, Wf - kPad - pctW, 10.0f, pctW, 22.0f, app.fonts.percent, pctColor,
                 HAlign::Right, VAlign::Middle, true);
    }

    // ---- Row 2: one thin bar, no gloss, no gradient ----
    const float barX = kPad, barW = Wf - kPad * 2.0f;
    float frac = 0.0f;
    bool barSuccess = false;
    if (app.state == State::Extracting) {
        frac = (float)app.permille / 1000.0f;
    } else if (app.state == State::Done || app.state == State::Launching) {
        frac = 1.0f;
        barSuccess = true;
    }
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    {
        // The empty track stays in every state: keeping the geometry fixed makes the window look
        // identical while it works, instead of reflowing when it finishes.
        SolidBrush track(Color(255, 234, 238, 245));
        FillRoundRect(g, barX, kBarY, barW, kBarH, kBarH / 2.0f, track);
        if (frac > 0.001f) {
            float fw = barW * frac;
            if (fw < kBarH) fw = kBarH;
            SolidBrush fb(barSuccess ? kSuccess : kAccent);
            FillRoundRect(g, barX, kBarY, fw, kBarH, kBarH / 2.0f, fb);
        }
    }

    // ---- Row 3: status text on the left, buttons on the right ----
    const float rowY = Hf - kBottomPad - kBtnH;
    float statusRight = Wf - kPad;
    for (auto& b : app.buttons) statusRight = std::min(statusRight, b.rect.X - 12.0f);
    const float statusW = std::max(60.0f, statusRight - kPad);

    if (app.state == State::Extracting) {
        std::wstring st;
        if (app.cancel.load()) {
            st = T(L"正在取消，请稍候…", L"Canceling, please wait…");
        } else if (app.currentFile.empty()) {
            st = T(L"正在准备释放…", L"Preparing to extract…");
        } else {
            st = app.currentFile;
        }
        DrawText(g, st, kPad, rowY, statusW, kBtnH, app.fonts.line, kTextMuted,
                 HAlign::Left, VAlign::Middle, false, true);
    } else if (app.state == State::Done) {
        std::wstring st = FormatStr(T(L"%d 个文件已释放完成", L"%d files extracted"), app.filesTotal);
        DrawText(g, st, kPad, rowY, statusW, kBtnH, app.fonts.line, kSuccessDark,
                 HAlign::Left, VAlign::Middle, true);
    } else if (app.state == State::Launching) {
        // Two very different waits share this state: a blink before the window closes, and the
        // whole lifetime of the program when the package has to outlive it to clean up after it.
        std::wstring st = app.waitingExit
            ? T(L"程序运行中，退出后将自动清理", L"Running - removed when it exits")
            : FormatStr(T(L"正在启动 %s …", L"Launching %s …"), app.launchedDisplay.c_str());
        DrawText(g, st, kPad, rowY, statusW, kBtnH, app.fonts.line, kSuccessDark,
                 HAlign::Left, VAlign::Middle, true);
    } else if (app.state == State::Canceled) {
        // Kept short on purpose: the status column shares the row with two buttons, and the
        // longer wording ("files created during this run were removed") ellipsized in English.
        DrawText(g, T(L"释放已取消，新释放的文件已清理", L"Canceled - created files removed"),
                 kPad, rowY, statusW, kBtnH, app.fonts.line, kTextMuted,
                 HAlign::Left, VAlign::Middle, false, true);
    } else { // Error / LaunchError: wrapped message above the buttons
        DrawTextWrapped(g, app.errorText, kPad, kBarY + 20.0f, barW, rowY - kBarY - 26.0f,
                        app.fonts.line, kDanger);
    }

    // ---- Buttons ----
    for (auto& b : app.buttons) DrawButton(g, app, b);

    // Blit
    BitBlt(hdc, 0, 0, W, H, app.bb.hdc, 0, 0, SRCCOPY);
}

// ---------------------------------------------------------------------------
// Window procedure
// ---------------------------------------------------------------------------

float ComputeScale(HWND hwnd) {
    float s = GetWindowScale(hwnd);
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    float availW = (float)(wa.right - wa.left) - 24.0f;
    float availH = (float)(wa.bottom - wa.top) - 48.0f;
    if (availW > 100 && availH > 100) {
        float fit = std::min(availW / kLogicalW, availH / (float)kTallH);
        if (fit < s) s = fit;
    }
    if (s < 0.55f) s = 0.55f;
    return s;
}

void UpdateWindowTitle(SfxApp& app) {
    // The display name is already a product-style name ("Acme"), stripped of the builder's
    // "_单文件" / "_Setup" suffix, so appending anything else would only produce "Acme - Setup".
    SetWindowTextW(app.hwnd, app.ar.displayName.empty() ? L"FolderPack" : app.ar.displayName.c_str());
}

void ShowErrorAndSet(SfxApp& app, const std::wstring& err) {
    app.state = State::Error;
    app.errorText = err;
    // Nothing has failed before this point in the process, so the buffer is still short - and this
    // is the one failure the worker never sees, which is why it flushes for itself.
    DbgLog(L"load failed: %s", err.c_str());
    FlushLog();
    MeasureErrorCard(app);
}

// The window only grows for failures, which need a wrapped message. Every other state keeps the
// compact height, so the bar never jumps around while extraction is running. There is no title bar
// and no frame, so the window size is exactly the client size.
void ResizeForState(SfxApp& app) {
    if (!app.hwnd) return;
    const int w = (int)(kLogicalW * app.scale + 0.5f);
    const int h = (int)(ClientHeightFor(app) * app.scale + 0.5f);
    RECT cur{};
    GetWindowRect(app.hwnd, &cur);
    if (cur.right - cur.left == w && cur.bottom - cur.top == h) return;
    SetWindowPos(app.hwnd, nullptr, cur.left, cur.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

// ---------------------------------------------------------------------------------------------
// Single instance
//
// A package is unpacked into one fixed folder, so two copies running at once write over each other
// and the loser reports a corrupt or failed extraction. That is exactly what a user produces when
// the first double-click seems to do nothing and they click again, so a second launch is refused
// instead of being allowed to damage the first one's work.
// ---------------------------------------------------------------------------------------------

constexpr wchar_t kInstanceProp[] = L"FolderPackInstanceKey";
constexpr wchar_t kActivateMsgName[] = L"FolderPackSfxActivate";

struct InstanceKey {
    uint64_t hash = 0;
    std::wstring mutexName;
};

// FNV-1a over the case-folded path. Case folding matters because Windows resolves
// "E:\SOFTWARE\x.exe" and "e:\software\x.exe" to the same file and the shell does not promise
// which spelling it passes on, so the guard must not depend on it.
//
// The name is built from the package's own path rather than a fixed string, which keeps two
// different packages able to run side by side, and it lives in Local\ so it stays inside the
// current logon session instead of needing the rights a Global\ name requires.
InstanceKey MakeInstanceKey() {
    uint64_t h = 14695981039346656037ull;
    for (wchar_t c : GetExePath()) {
        if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
        h ^= (uint64_t)(uint16_t)c;
        h *= 1099511628211ull;
    }
    InstanceKey key;
    key.hash = h;
    wchar_t name[64];
    swprintf(name, 64, L"Local\\FolderPack.%016llx", (unsigned long long)h);
    key.mutexName = name;
    return key;
}

UINT ActivateMessage() {
    static const UINT id = RegisterWindowMessageW(kActivateMsgName);
    return id;
}

struct FindCtx {
    ULONG_PTR key;
    HWND hwnd;
};

// Matched on class plus the key stored in the window property, not on the class alone: a user can
// legitimately have two different packages running, and raising the wrong card would be worse than
// raising none.
BOOL CALLBACK FindInstanceProc(HWND hwnd, LPARAM lp) {
    FindCtx* ctx = (FindCtx*)lp;
    wchar_t cls[64] = { 0 };
    if (GetClassNameW(hwnd, cls, 64) <= 0) return TRUE;
    if (wcscmp(cls, L"FolderPackSfxWindowClass") != 0) return TRUE;
    if ((ULONG_PTR)GetPropW(hwnd, kInstanceProp) != ctx->key) return TRUE;
    ctx->hwnd = hwnd;
    return FALSE;
}

// Run by the copy that lost the race. It never creates a window; it only asks the copy that is
// already working to come forward, so the second double-click produces a visible reaction instead
// of a failure.
void ActivateRunningInstance(uint64_t key) {
    HWND hwnd = nullptr;
    int attempts = 0;
    // The winner may still be inside CreateWindowExW when it already owns the mutex, so the search
    // is retried briefly rather than giving up on a window that does not exist yet.
    for (; attempts < 40 && !hwnd; ++attempts) {
        FindCtx ctx{ (ULONG_PTR)key, nullptr };
        EnumWindows(FindInstanceProc, (LPARAM)&ctx);
        hwnd = ctx.hwnd;
        if (!hwnd) Sleep(50);
    }
    DbgLog(L"single-instance: handover after %d attempt(s), window=%p", attempts, (void*)hwnd);
    if (!hwnd) return;
    // The copy the user just started still holds the foreground rights the older one has lost, so it
    // has to hand them over before the old window is allowed to raise itself.
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid) AllowSetForegroundWindow(pid);
    PostMessageW(hwnd, ActivateMessage(), 0, 0);
}

// Brings a card that is already on screen back in front of the user. SetForegroundWindow is refused
// unless the caller owns the foreground, which a process that has been running for a while does not,
// so the input queue of the thread that does own it is borrowed for the duration of the call.
void RaiseCard(HWND hwnd) {
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    HWND fg = GetForegroundWindow();
    const DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    const DWORD self = GetCurrentThreadId();
    const bool borrowed = fgThread != 0 && fgThread != self && AttachThreadInput(self, fgThread, TRUE);
    SetForegroundWindow(hwnd);
    BringWindowToTop(hwnd);
    if (borrowed) AttachThreadInput(self, fgThread, FALSE);
    // A click that changes nothing visible is exactly the confusion this guard exists to remove, and
    // the taskbar flash is the one signal the foreground lock cannot refuse.
    if (GetForegroundWindow() != hwnd) {
        FLASHWINFO fw{ sizeof(fw), hwnd, FLASHW_ALL | FLASHW_TIMERNOFG, 0, 0 };
        FlashWindowEx(&fw);
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    SfxApp* app = (SfxApp*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == ActivateMessage()) {
        // Only a card that is really on screen is worth raising. A quiet package hides its window on
        // purpose, and popping it up here would undo the one thing that was asked of it.
        const BOOL visible = IsWindowVisible(hwnd);
        if (app && visible) RaiseCard(hwnd);
        DbgLog(L"activate: visible=%d foreground=%p card=%p", (int)visible, (void*)GetForegroundWindow(), (void*)hwnd);
        return 0;
    }
    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
        app = (SfxApp*)cs->lpCreateParams;
        app->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)app);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    case WM_CREATE: {
        if (!app) return -1;
        g_app = app;
        // Tagged before anything slow happens, so a copy that loses the single-instance race and is
        // already searching for this window can find it from the first moment it exists.
        SetPropW(hwnd, kInstanceProp, (HANDLE)(ULONG_PTR)app->instanceKey);
        app->fonts.Create(app->lang);
        LoadAppIcon(*app);
        // Light chrome: there is no caption to tint, and a dark system edge would fight the card.
        ApplyWindowChrome(hwnd, false, false);
        {
            // Let the system-drawn edge use the same hairline as the painted one, so the rounded
            // card reads as a single border instead of two.
            const COLORREF edge = RGB(kBorder.GetR(), kBorder.GetG(), kBorder.GetB());
            DwmSetWindowAttribute(hwnd, 34 /* DWMWA_BORDER_COLOR */, &edge, sizeof(edge));
        }
        std::wstring err;
        if (!LoadArchive(*app, app->targetOverride, app->noRun, err)) {
            // Nothing loaded, so ParseConfig never filled in the display name. Build one from
            // whatever the partial read managed to collect, so the error card still says which
            // file failed instead of a blank line.
            if (app->ar.displayName.empty()) {
                app->ar.displayName = StripPackagingSuffix(app->ar.packageName);
                if (app->ar.displayName.empty()) app->ar.displayName = L"FolderPack";
            }
            UpdateWindowTitle(*app);
            ShowErrorAndSet(*app, err);
            BuildButtons(*app);
        } else {
            app->loaded = true;
            UpdateWindowTitle(*app);
            app->filesTotal = app->ar.fileCount;
            app->totalComp = app->ar.totalComp;
            app->state = State::Extracting;
            BuildButtons(*app);
            SetTimer(hwnd, kTimerStart, 120, nullptr);
        }
        ResizeForState(*app);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (app) {
            RECT rc; GetClientRect(hwnd, &rc);
            PaintSfx(*app, hdc, rc.right - rc.left, rc.bottom - rc.top);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    // With no title bar there is no caption to drag by, so the empty parts of the card behave like
    // one. Buttons stay in the client area so they still receive their own clicks.
    case WM_NCHITTEST: {
        if (!app) break;
        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &pt);
        if (FindBtn(*app, (float)pt.x / app->scale, (float)pt.y / app->scale)) return HTCLIENT;
        return HTCAPTION;
    }
    case WM_MOUSEMOVE: {
        if (!app) break;
        if (!app->mouseTracked) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            app->mouseTracked = true;
        }
        float x = (float)GET_X_LPARAM(lp) / app->scale;
        float y = (float)GET_Y_LPARAM(lp) / app->scale;
        const Btn* b = FindBtn(*app, x, y);
        int id = b ? b->id : 0;
        if (id != app->hoverBtn) { app->hoverBtn = id; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    }
    case WM_MOUSELEAVE:
        if (app) {
            app->mouseTracked = false;
            if (app->hoverBtn || app->pressedBtn) { app->hoverBtn = 0; app->pressedBtn = 0; InvalidateRect(hwnd, nullptr, FALSE); }
        }
        return 0;
    case WM_SETCURSOR:
        if (app && LOWORD(lp) == HTCLIENT) {
            POINT pt; GetCursorPos(&pt); ScreenToClient(hwnd, &pt);
            float x = (float)pt.x / app->scale, y = (float)pt.y / app->scale;
            if (FindBtn(*app, x, y)) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        }
        break;
    case WM_LBUTTONDOWN: {
        if (!app) break;
        float x = (float)GET_X_LPARAM(lp) / app->scale;
        float y = (float)GET_Y_LPARAM(lp) / app->scale;
        const Btn* b = FindBtn(*app, x, y);
        if (b) {
            app->pressedBtn = b->id;
            SetCapture(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (!app) break;
        float x = (float)GET_X_LPARAM(lp) / app->scale;
        float y = (float)GET_Y_LPARAM(lp) / app->scale;
        int pressed = app->pressedBtn;
        app->pressedBtn = 0;
        if (GetCapture() == hwnd) ReleaseCapture();
        const Btn* b = FindBtn(*app, x, y);
        if (pressed && b && b->id == pressed) {
            OnButton(*app, pressed);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_TIMER:
        if (!app) break;
        if (wp == kTimerStart) {
            KillTimer(hwnd, kTimerStart);
            if (app->state == State::Extracting && !app->thread) StartExtraction(*app);
            return 0;
        }
        if (wp == kTimerClose) {
            KillTimer(hwnd, kTimerClose);
            if (app->state == State::Launching) DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_APP_PROGRESS: {
        if (!app) break;
        ProgressMsg* m = (ProgressMsg*)lp;
        if (m) {
            app->permille = m->permille;
            app->filesDone = m->filesDone;
            app->filesTotal = m->filesTotal;
            app->doneComp = m->doneComp;
            app->totalComp = m->totalComp;
            app->currentFile = m->current;
            delete m;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_APP_DONE: {
        if (!app) break;
        if (app->thread) { WaitForSingleObject(app->thread, INFINITE); CloseHandle(app->thread); app->thread = nullptr; }
        if (app->closing) { DestroyWindow(hwnd); return 0; }
        app->permille = 1000;
        app->currentFile.clear();
        if (app->ar.runAfter) {
            std::wstring err;
            if (LaunchProgram(*app, err)) {
                app->state = State::Launching;
                app->errorText.clear();
                if (app->child) {
                    // Wait for the program, then delete: the window stays up in the meantime and
                    // closes itself once the folder is gone (WM_APP_CLEANED).
                    app->waitingExit = true;
                    app->thread = CreateThread(nullptr, 0, CleanupThread, app, 0, nullptr);
                } else {
                    SetTimer(hwnd, kTimerClose, 750, nullptr);
                }
            } else {
                app->state = State::LaunchError;
                app->errorText = err;
                MeasureErrorCard(*app);
            }
        } else {
            app->state = State::Done;
            // Nothing left to do and nobody to tell. A quiet package with no program to run - or
            // one started with /no-run - would otherwise sit on an invisible "Done" card forever.
            if (app->ar.silent) { DestroyWindow(hwnd); return 0; }
        }
        if (app->ar.silent && (app->state == State::LaunchError)) ShowWindow(hwnd, SW_SHOWNORMAL);
        BuildButtons(*app);
        ResizeForState(*app);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_APP_CLEANED: {
        if (!app) break;
        if (app->thread) { WaitForSingleObject(app->thread, INFINITE); CloseHandle(app->thread); app->thread = nullptr; }
        // Nothing is left on disk, so there is nothing to confirm: the window just goes away.
        DestroyWindow(hwnd);
        return 0;
    }
    case WM_APP_ERROR: {
        if (!app) break;
        TextMsg* m = (TextMsg*)lp;
        if (app->thread) { WaitForSingleObject(app->thread, INFINITE); CloseHandle(app->thread); app->thread = nullptr; }
        if (m) { app->errorText = m->text; delete m; }
        if (app->closing) { DestroyWindow(hwnd); return 0; }
        app->state = State::Error;
        // A quiet package only ever speaks up when something went wrong, so this is the moment its
        // window becomes visible.
        if (app->ar.silent) ShowWindow(hwnd, SW_SHOWNORMAL);
        MeasureErrorCard(*app);
        BuildButtons(*app);
        ResizeForState(*app);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_APP_CANCELED: {
        if (!app) break;
        if (app->thread) { WaitForSingleObject(app->thread, INFINITE); CloseHandle(app->thread); app->thread = nullptr; }
        if (app->closing) { DestroyWindow(hwnd); return 0; }
        app->state = State::Canceled;
        app->permille = 0;
        app->currentFile.clear();
        BuildButtons(*app);
        ResizeForState(*app);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_CLOSE: {
        if (!app) { DestroyWindow(hwnd); return 0; }
        if (app->waitingExit) {
            // The program is still running and the folder has to disappear afterwards. Hiding the
            // window lets that happen instead of killing the cleanup with the process.
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        if (app->state == State::Extracting && app->thread) {
            if (!AskConfirm(*app, T(L"释放尚未完成", L"Extraction in progress"),
                            T(L"确定要取消并退出吗？本次新释放的文件将被清理。",
                              L"Cancel and exit? Files created during this run will be removed."),
                            T(L"退出", L"Exit"), T(L"继续释放", L"Keep extracting"), false)) return 0;
            app->closing = true;
            app->cancel.store(true);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        DestroyWindow(hwnd);
        return 0;
    }
    case WM_DPICHANGED: {
        if (app) {
            app->scale = ComputeScale(hwnd);
            LoadAppIcon(*app);
            MeasureErrorCard(*app);
            RECT* suggested = (RECT*)lp;
            const int w = (int)(kLogicalW * app->scale + 0.5f);
            const int h = (int)(ClientHeightFor(*app) * app->scale + 0.5f);
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_DESTROY: {
        if (app) {
            if (app->thread) {
                app->cancel.store(true);
                WaitForSingleObject(app->thread, INFINITE);
                CloseHandle(app->thread);
                app->thread = nullptr;
            }
            if (app->ar.file != INVALID_HANDLE_VALUE) { CloseHandle(app->ar.file); app->ar.file = INVALID_HANDLE_VALUE; }
            if (app->child) { CloseHandle(app->child); app->child = nullptr; }
            // The window is gone, so a later launch may start a fresh run; the OS would drop the
            // handle on exit anyway, this just makes the ordering explicit.
            if (app->instanceMutex) { CloseHandle(app->instanceMutex); app->instanceMutex = nullptr; }
            delete app->appIcon;
            app->appIcon = nullptr;
            app->fonts.Reset();
            app->bb.Destroy();
        }
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmdShow) {
    const ULONGLONG t0 = GetTickCount64();
    // Guard first, before anything expensive is set up. A package that is still unpacking must not be
    // started again: both copies would write into the same folder, and two writers is how an
    // impatient second double-click turns into a failed or corrupt extraction. The copy that loses
    // creates no window and reports no error - it raises the card that is already on screen and
    // leaves, so the click visibly does something.
    const InstanceKey once = MakeInstanceKey();
    SetLastError(0);
    HANDLE instanceMutex = CreateMutexW(nullptr, FALSE, once.mutexName.c_str());
    const DWORD onceErr = GetLastError();
    // ACCESS_DENIED means the name is held by a process this one may not even open - an elevated
    // copy of the same package - which is still the same package already running.
    const bool alreadyRunning =
        instanceMutex ? (onceErr == ERROR_ALREADY_EXISTS) : (onceErr == ERROR_ACCESS_DENIED);
    if (alreadyRunning) {
        DbgLog(L"single-instance: duplicate launch, %llu ms into the process",
               (unsigned long long)(GetTickCount64() - t0));
        ActivateRunningInstance(once.hash);
        if (instanceMutex) CloseHandle(instanceMutex);
        return 0;
    }
    // Any other failure means the guard is unavailable (out of handles, rejected name). The package
    // still has a job to do, so it runs unguarded instead of refusing to unpack at all.

    // Before the first path is built: from here on, this thread sees the machine the way the package
    // was written for. See UnderWow64 above.
    DisableRedirectionIfWow64();

    typedef BOOL(WINAPI* SetDpiCtxFn)(DPI_AWARENESS_CONTEXT);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        auto fn = (SetDpiCtxFn)(void*)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (fn) fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    GdiplusStartupInput gdipIn;
    ULONG_PTR gdipToken = 0;
    GdiplusStartup(&gdipToken, &gdipIn, nullptr);

    SfxApp app;
    app.lang = ResolveLanguage(L"");
    app.targetOverride.clear();
    app.noRun = false;
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argv) {
            for (int i = 1; i < argc; ++i) {
                std::wstring a = argv[i];
                if (StartsWithI(a, L"/dir=")) app.targetOverride = a.substr(5);
                else if (IEquals(a, L"/dir") && i + 1 < argc) app.targetOverride = argv[++i];
                else if (IEquals(a, L"/no-run") || IEquals(a, L"--no-run")) app.noRun = true;
            }
            LocalFree(argv);
        }
    }

    // Filled in before the window exists: WM_CREATE tags the window with the key, and the mutex has
    // to stay held until that window is destroyed.
    app.instanceMutex = instanceMutex;
    app.instanceKey = once.hash;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hIconSm = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"FolderPackSfxWindowClass";
    RegisterClassExW(&wc);

    app.scale = ComputeScale(nullptr);
    // Borderless card: no caption, no frame, no resize grip. WS_SYSMENU is kept so Alt+F4 and the
    // system menu still work; WS_EX_APPWINDOW keeps the window in the taskbar as a popup.
    DWORD style = WS_POPUP | WS_SYSMENU;
    DWORD exStyle = WS_EX_APPWINDOW;
    const int winW = (int)(kLogicalW * app.scale + 0.5f);
    const int winH = (int)(kNormalH * app.scale + 0.5f);

    HWND hwnd = CreateWindowExW(exStyle, wc.lpszClassName, L"FolderPack", style, CW_USEDEFAULT, CW_USEDEFAULT,
                                winW, winH, nullptr, nullptr, hInst, &app);
    if (!hwnd) return 1;
    app.hwnd = hwnd;
    CenterWindow(hwnd, winW, winH);
    // The archive is already parsed (WM_CREATE), so the quiet flag is known by now: such a package
    // runs with no window at all and only shows one if it has something to complain about.
    ShowWindow(hwnd, app.ar.silent ? SW_HIDE : nCmdShow);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    GdiplusShutdown(gdipToken);
    CoUninitialize();
    return 0;
}
