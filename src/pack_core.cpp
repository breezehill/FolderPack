#include "pack_core.h"
#include "format.h"
#include "miniz.h"
#include "LzmaEnc.h"
#include "Alloc.h"

#include <algorithm>
#include <cstring>
#include <functional>

namespace fpk {

namespace {

constexpr DWORD kChunk = 64 * 1024;

// Machine values from the PE header, the two this program can build.
constexpr uint16_t kMachineI386  = 0x014c;
constexpr uint16_t kMachineAmd64 = 0x8664;

// Reads IMAGE_FILE_HEADER.Machine out of a PE image held in memory; 0 when the bytes are not a PE.
// This is the one thing the caller can get wrong in a way nobody notices until the package is
// double-clicked on the target machine, where a mismatched stub fails with "not a valid Win32
// application" and no explanation. Two bytes of header are cheaper than that phone call.
uint16_t PeMachine(const void* data, size_t size) {
    const unsigned char* p = (const unsigned char*)data;
    if (!p || size < 0x40 || p[0] != 'M' || p[1] != 'Z') return 0;
    uint32_t lfanew = 0;
    memcpy(&lfanew, p + 0x3C, sizeof(lfanew));
    if ((uint64_t)lfanew + 6 > size) return 0;
    if (p[lfanew] != 'P' || p[lfanew + 1] != 'E') return 0;
    uint16_t machine = 0;
    memcpy(&machine, p + lfanew + 4, sizeof(machine));
    return machine;
}

struct RawItem {
    std::wstring rel;
    std::wstring full;
    bool is_dir = false;
    uint64_t size = 0;
    uint64_t mtime = 0;
    uint32_t attrs = 0;
};

int CompareRel(const RawItem& a, const RawItem& b) {
    return CompareStringOrdinal(a.rel.c_str(), (int)a.rel.size(), b.rel.c_str(), (int)b.rel.size(), TRUE) - 2;
}

bool EnumerateRecursive(const std::wstring& dir, const std::wstring& relPrefix, int depth,
                        std::vector<RawItem>& dirs, std::vector<RawItem>& files,
                        int& skipped, int& junk, std::wstring& err) {
    if (depth > 128) {
        err = dir;
        return false;
    }
    std::wstring pattern = JoinPath(dir, L"*");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(MakeLongPath(pattern).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_NO_MORE_FILES) return true;
        err = dir + L" (" + Win32ErrorText(e) + L")";
        return false;
    }
    bool ok = true;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            ++skipped;
            continue;
        }
        std::wstring name = fd.cFileName;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && IsSystemJunkFile(name)) {
            ++junk;
            continue;
        }
        std::wstring rel = relPrefix.empty() ? name : relPrefix + L"\\" + name;
        std::wstring full = JoinPath(dir, name);
        RawItem it;
        it.rel = rel;
        it.full = full;
        it.attrs = fd.dwFileAttributes;
        it.mtime = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        it.is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (it.is_dir) {
            dirs.push_back(it);
            if (!EnumerateRecursive(full, rel, depth + 1, dirs, files, skipped, junk, err)) { ok = false; break; }
        } else {
            it.size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            files.push_back(it);
        }
    } while (FindNextFileW(h, &fd));
    DWORD last = GetLastError();
    FindClose(h);
    if (ok && last != ERROR_NO_MORE_FILES) {
        err = dir + L" (" + Win32ErrorText(last) + L")";
        return false;
    }
    return ok;
}

bool Enumerate(const std::wstring& root, std::vector<RawItem>& dirs, std::vector<RawItem>& files,
               int& skipped, int& junk, std::wstring& err) {
    dirs.clear();
    files.clear();
    skipped = 0;
    junk = 0;
    err.clear();
    if (!EnumerateRecursive(root, L"", 0, dirs, files, skipped, junk, err)) return false;
    std::sort(dirs.begin(), dirs.end(), [](const RawItem& a, const RawItem& b) { return CompareRel(a, b) < 0; });
    std::sort(files.begin(), files.end(), [](const RawItem& a, const RawItem& b) { return CompareRel(a, b) < 0; });
    return true;
}

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle(HANDLE x) : h(x) {}
    ~Handle() { Close(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    void Close() { if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); h = INVALID_HANDLE_VALUE; } }
    bool valid() const { return h != INVALID_HANDLE_VALUE; }
};

bool EnsureDirectoryTree(const std::wstring& dir) {
    if (dir.empty()) return false;
    if (IsDirectory(dir)) return true;
    std::wstring parent = DirName(dir);
    if (!parent.empty() && parent != dir && !IsDirectory(parent)) {
        if (!EnsureDirectoryTree(parent)) return false;
    }
    std::wstring lp = MakeLongPath(dir);
    if (CreateDirectoryW(lp.c_str(), nullptr)) return true;
    DWORD e = GetLastError();
    return e == ERROR_ALREADY_EXISTS && IsDirectory(dir);
}

void AppendBytes(std::vector<uint8_t>& v, const void* data, size_t n) {
    const uint8_t* p = (const uint8_t*)data;
    v.insert(v.end(), p, p + n);
}

bool IsSafeRelativeRunPath(const std::wstring& p) {
    if (p.empty()) return true;
    if (p[0] == L'\\' || p[0] == L'/') return false;
    if (p.size() >= 2 && p[1] == L':') return false;
    size_t i = 0;
    while (i < p.size()) {
        size_t j = p.find_first_of(L"\\/", i);
        std::wstring part = p.substr(i, j == std::wstring::npos ? std::wstring::npos : j - i);
        if (part == L"..") return false;
        if (j == std::wstring::npos) break;
        i = j + 1;
    }
    return true;
}

std::wstring NormalizeRunPath(std::wstring p) {
    for (auto& c : p) if (c == L'/') c = L'\\';
    while (p.rfind(L".\\", 0) == 0) p = p.substr(2);
    while (!p.empty() && p.front() == L'\\') p.erase(p.begin());
    return p;
}

// The archive stores the destination as an absolute path. A relative one would otherwise be
// resolved against whatever directory the package happens to be started from.
//
// One exception: a path carrying an environment reference (%TEMP%, %USERPROFILE%, %EXEDIR%, ...) is
// kept exactly as typed. Turning it into an absolute path here would bake *this* machine's value
// into the package — the extractor is the only place that can resolve it correctly, and it does so
// after substituting %EXEDIR%.
std::wstring MakeAbsolutePath(const std::wstring& path) {
    if (path.empty()) return path;
    if (path.find(L'%') != std::wstring::npos) return path;
    if (path.size() >= 2 && path[1] == L':') return path;
    if (path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\') return path;
    std::wstring buf(MAX_PATH * 4, L'\0');
    for (;;) {
        DWORD n = GetFullPathNameW(path.c_str(), (DWORD)buf.size(), &buf[0], nullptr);
        if (n == 0) return path;
        if (n < buf.size()) {
            buf.resize(n);
            return buf;
        }
        buf.assign((size_t)n + 1, L'\0');
    }
}

// ---- Resource inheritance: copy the launcher's icon and version info onto the SFX stub ----

struct ResBlob {
    int id = 0;
    std::vector<uint8_t> data;
};

struct ResNames {
    std::vector<int> ids;
    std::vector<std::wstring> names;
};

BOOL CALLBACK EnumResNameProc2(HMODULE, LPCWSTR, LPWSTR name, LONG_PTR lp) {
    ResNames* rn = (ResNames*)lp;
    if (IS_INTRESOURCE(name)) rn->ids.push_back((int)(INT_PTR)name);
    else rn->names.push_back(name);
    return TRUE;
}

// One concrete (type, name, language) triple inside a module. Needed because UpdateResourceW
// matches on all three: writing language-neutral data next to an existing 0x0409 entry creates a
// second copy and FindResource keeps returning the original, so the icon never changes.
struct ResItem {
    bool named = false;
    int id = 0;
    std::wstring name;
    WORD lang = 0;

    LPCWSTR NameArg() const { return named ? name.c_str() : MAKEINTRESOURCEW(id); }
};

struct ResScan {
    LPCWSTR type = nullptr;
    std::vector<ResItem>* out = nullptr;
};

BOOL CALLBACK EnumResLangProc(HMODULE, LPCWSTR, LPCWSTR, WORD lang, LONG_PTR lp) {
    ((std::vector<WORD>*)lp)->push_back(lang);
    return TRUE;
}

BOOL CALLBACK EnumResItemProc(HMODULE mod, LPCWSTR type, LPWSTR name, LONG_PTR lp) {
    ResScan* scan = (ResScan*)lp;
    std::vector<WORD> langs;
    EnumResourceLanguagesW(mod, type, name, EnumResLangProc, (LONG_PTR)&langs);
    if (langs.empty()) langs.push_back(0);
    for (WORD lang : langs) {
        ResItem item;
        item.lang = lang;
        if (IS_INTRESOURCE(name)) {
            item.id = (int)(INT_PTR)name;
        } else {
            item.named = true;
            item.name = name;
        }
        scan->out->push_back(item);
    }
    return TRUE;
}

std::vector<ResItem> ScanResources(HMODULE mod, LPCWSTR type) {
    std::vector<ResItem> items;
    ResScan scan{ type, &items };
    EnumResourceNamesW(mod, type, EnumResItemProc, (LONG_PTR)&scan);
    return items;
}

bool LoadResBlob(HMODULE mod, LPCWSTR type, LPCWSTR name, std::vector<uint8_t>& out) {
    HRSRC r = FindResourceW(mod, name, type);
    if (!r) return false;
    DWORD sz = SizeofResource(mod, r);
    if (sz == 0) return false;
    HGLOBAL g = LoadResource(mod, r);
    const void* p = g ? LockResource(g) : nullptr;
    if (!p) return false;
    const uint8_t* b = (const uint8_t*)p;
    out.assign(b, b + sz);
    return true;
}

bool LoadResBlob(HMODULE mod, LPCWSTR type, int id, std::vector<uint8_t>& out) {
    return LoadResBlob(mod, type, MAKEINTRESOURCEW(id), out);
}

bool IsPeFile(const std::wstring& path) {
    Handle h(CreateFileW(MakeLongPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h.valid()) return false;
    unsigned char mz[2] = { 0, 0 };
    DWORD got = 0;
    if (!ReadFile(h.h, mz, 2, &got, nullptr) || got != 2) return false;
    return mz[0] == 'M' && mz[1] == 'Z';
}

// A GRPICONDIR is a 6-byte header (wReserved, wType, wCount) followed by 14-byte entries whose
// last field is the RT_ICON id of that image. Two things must be verified before a group can be
// trusted, because packed binaries happily park junk under this resource type: wReserved has to be
// 0 with wType 1, and every referenced RT_ICON has to exist. AdskUAT.exe is a live example -- the
// real group is named DEFAULT_ICON, while ids 1151 and 1152 are 20 bytes of random noise whose
// ids resolve to nothing. Taking the lowest numeric id therefore picked garbage and lost the icon.
struct IconGroup {
    std::vector<uint8_t> group;
    std::vector<ResBlob> images;
    int entries = 0;      // sizes that actually loaded
    unsigned largest = 0; // widest declared edge, in pixels
    bool named = false;   // came from a string name rather than a numeric id
    int id = 0;
    bool usable = false;
};

IconGroup ReadIconGroup(HMODULE mod, LPCWSTR name, bool named, int numericId) {
    IconGroup c;
    c.named = named;
    c.id = numericId;
    std::vector<uint8_t> raw;
    if (!LoadResBlob(mod, RT_GROUP_ICON, name, raw)) return c;
    auto u16 = [&](size_t off) -> unsigned {
        return off + 2 <= raw.size() ? (unsigned)(raw[off] | (raw[off + 1] << 8)) : 0u;
    };
    if (raw.size() < 6 || u16(0) != 0 || u16(2) != 1) return c; // not a GRPICONDIR at all
    const unsigned count = u16(4);
    if (count == 0 || count > 64 || 6 + (size_t)count * 14 > raw.size()) return c;

    // The directory is rebuilt from the images that actually loaded, and dwBytesInRes is rewritten
    // to the real byte count. A group with one dangling reference then still yields a valid icon
    // instead of being thrown away, and a lying directory cannot reach the shell.
    c.group.assign(6, 0);
    c.group[2] = 1; // type = icon
    for (unsigned i = 0; i < count; ++i) {
        const size_t off = 6 + (size_t)i * 14;
        const unsigned w = raw[off] ? raw[off] : 256;
        const unsigned h = raw[off + 1] ? raw[off + 1] : 256;
        ResBlob b;
        b.id = (int)u16(off + 12);
        if (!LoadResBlob(mod, RT_ICON, b.id, b.data)) continue; // dangling reference
        if (w > c.largest) c.largest = w;
        if (h > c.largest) c.largest = h;
        c.group.insert(c.group.end(), raw.begin() + off, raw.begin() + off + 12);
        c.group.push_back((uint8_t)(b.id & 0xFF));
        c.group.push_back((uint8_t)((b.id >> 8) & 0xFF));
        const uint32_t actual = (uint32_t)b.data.size();
        uint8_t* entry = c.group.data() + c.group.size() - 14;
        entry[8] = (uint8_t)(actual & 0xFF);
        entry[9] = (uint8_t)((actual >> 8) & 0xFF);
        entry[10] = (uint8_t)((actual >> 16) & 0xFF);
        entry[11] = (uint8_t)((actual >> 24) & 0xFF);
        c.images.push_back(std::move(b));
    }
    c.entries = (int)c.images.size();
    const uint16_t n = (uint16_t)c.entries;
    c.group[4] = (uint8_t)(n & 0xFF);
    c.group[5] = (uint8_t)(n >> 8);
    c.usable = !c.images.empty();
    return c;
}

// Ranking, in order: usable at all, then the group carrying the most sizes (a full 16/32/48/256
// ladder stays sharp wherever the shell asks for it, while a one-entry group gets stretched), then
// a named group (DEFAULT_ICON / MAINICON / IDI_APPICON are the shell's favourites), then the one
// with the biggest image, and finally the lowest id so the choice is stable.
bool BetterIconGroup(const IconGroup& a, const IconGroup& b) {
    if (a.usable != b.usable) return a.usable;
    if (a.entries != b.entries) return a.entries > b.entries;
    if (a.named != b.named) return a.named;
    if (a.largest != b.largest) return a.largest > b.largest;
    return a.id < b.id;
}

// Everything a package can take over from the outside world: an icon group plus the images that
// group refers to, and a VERSIONINFO block. The two halves are resolved independently, because an
// .ico file can supply the icon while the version properties still come from the program to run.
struct ResPayload {
    bool hasIcon = false;
    std::vector<uint8_t> group;
    std::vector<ResBlob> images;
    bool hasVersion = false;
    std::vector<uint8_t> version;
};

bool ReadWholeFile(const std::wstring& path, std::vector<uint8_t>& out) {
    Handle h(CreateFileW(MakeLongPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h.valid()) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h.h, &size) || size.QuadPart <= 0 || size.QuadPart > (64LL << 20)) return false;
    out.resize((size_t)size.QuadPart);
    DWORD got = 0;
    return ReadFile(h.h, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size();
}

// Icon from a standalone .ico file. ICONDIR entries are 16 bytes and end with a file offset; the
// resource form (GRPICONDIR) uses 14 bytes and ends with the RT_ICON id instead, so the directory
// has to be rebuilt entry by entry while the pixel data is copied out verbatim.
bool LoadIconFromIco(const std::wstring& path, ResPayload& out, std::wstring& err) {
    std::vector<uint8_t> file;
    if (!ReadWholeFile(path, file)) {
        err = path + L" (" + Win32ErrorText(GetLastError()) + L")";
        return false;
    }
    auto u16 = [&](size_t off) -> unsigned {
        return off + 2 <= file.size() ? (unsigned)(file[off] | (file[off + 1] << 8)) : 0u;
    };
    auto u32 = [&](size_t off) -> unsigned {
        if (off + 4 > file.size()) return 0u;
        return (unsigned)file[off] | ((unsigned)file[off + 1] << 8) | ((unsigned)file[off + 2] << 16) |
               ((unsigned)file[off + 3] << 24);
    };
    if (file.size() < 6 || u16(0) != 0 || u16(2) != 1) {
        err = path + L" (not an icon file)";
        return false;
    }
    unsigned count = u16(4);
    if (count == 0 || count > 64) {
        err = path + L" (no images in icon file)";
        return false;
    }
    out.group.assign(6, 0);
    out.group[2] = 1; // type = icon
    out.group[4] = (uint8_t)(count & 0xFF);
    out.group[5] = (uint8_t)(count >> 8);
    for (unsigned i = 0; i < count; ++i) {
        size_t off = 6 + (size_t)i * 16;
        unsigned bytes = u32(off + 8);
        unsigned imageOff = u32(off + 12);
        if (off + 16 > file.size() || bytes == 0 || (uint64_t)imageOff + bytes > file.size()) {
            err = path + L" (truncated icon file)";
            return false;
        }
        ResBlob b;
        b.id = (int)(i + 1);
        b.data.assign(file.begin() + imageOff, file.begin() + imageOff + bytes);
        // Bytes 0..11 of an ICONDIRENTRY are exactly bWidth..dwBytesInRes, which is also the first
        // 12 bytes of a GRPICONDIRENTRY; only dwImageOffset (12..15) is replaced by the id.
        out.group.insert(out.group.end(), file.begin() + off, file.begin() + off + 12);
        out.group.push_back((uint8_t)(b.id & 0xFF));
        out.group.push_back((uint8_t)((b.id >> 8) & 0xFF));
        out.images.push_back(std::move(b));
    }
    out.hasIcon = !out.images.empty();
    if (!out.hasIcon) err = path + L" (no images in icon file)";
    return out.hasIcon;
}

// Icon of a PE image (the program to run, or an .exe/.dll picked by hand): the group the shell
// shows, plus only the RT_ICON images that group refers to.
bool LoadIconFromPe(const std::wstring& path, ResPayload& out, std::wstring& err) {
    // Check the MZ signature first: LoadLibraryExW on a .bat returns ERROR_BAD_EXE_FORMAT, whose
    // message ("%1 is not a valid Win32 application") is far less clear than saying so directly.
    if (!IsPeFile(path)) {
        err = path + L" (not a Windows program)";
        return false;
    }
    HMODULE mod = LoadLibraryExW(MakeLongPath(path).c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
    if (!mod) {
        err = path + L" (" + Win32ErrorText(GetLastError()) + L")";
        return false;
    }
    // Walk every group instead of trusting the lowest numeric id: the shell prefers a named group,
    // and protected binaries often park decoy ids that sort ahead of the real one.
    ResNames groups;
    EnumResourceNamesW(mod, RT_GROUP_ICON, EnumResNameProc2, (LONG_PTR)&groups);
    IconGroup best;
    bool have = false;
    for (const std::wstring& name : groups.names) {
        IconGroup c = ReadIconGroup(mod, name.c_str(), true, 0);
        if (!c.usable) continue;
        if (!have || BetterIconGroup(c, best)) { best = std::move(c); have = true; }
    }
    for (int id : groups.ids) {
        IconGroup c = ReadIconGroup(mod, MAKEINTRESOURCEW(id), false, id);
        if (!c.usable) continue;
        if (!have || BetterIconGroup(c, best)) { best = std::move(c); have = true; }
    }
    FreeLibrary(mod);
    if (have) {
        out.group = std::move(best.group);
        out.images = std::move(best.images);
    }
    out.hasIcon = have && !out.images.empty();
    if (!out.hasIcon) err = path + L" (no icon resource)";
    return out.hasIcon;
}

// VERSIONINFO of a PE image.
bool LoadVersionFromPe(const std::wstring& path, ResPayload& out, std::wstring& err) {
    if (!IsPeFile(path)) {
        err = path + L" (not a Windows program)";
        return false;
    }
    HMODULE mod = LoadLibraryExW(MakeLongPath(path).c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
    if (!mod) {
        err = path + L" (" + Win32ErrorText(GetLastError()) + L")";
        return false;
    }
    ResNames versions;
    EnumResourceNamesW(mod, RT_VERSION, EnumResNameProc2, (LONG_PTR)&versions);
    bool found = false;
    if (!versions.ids.empty()) {
        found = LoadResBlob(mod, RT_VERSION, *std::min_element(versions.ids.begin(), versions.ids.end()), out.version);
    } else if (!versions.names.empty()) {
        found = LoadResBlob(mod, RT_VERSION, versions.names.front().c_str(), out.version);
    }
    FreeLibrary(mod);
    out.hasVersion = found;
    if (!found) err = path + L" (no version resource)";
    return found;
}

bool HasIcoExtension(const std::wstring& path) {
    std::wstring base = ToLower(BaseName(path));
    return base.size() > 4 && base.compare(base.size() - 4, 4, L".ico") == 0;
}

// ---------------------------------------------------------------------------
// Elevation. The stub is linked without a requestedExecutionLevel, so a package never nags for
// administrator rights unless its author asked for it. There is no runtime switch for this: the
// level lives in the PE manifest, which Windows reads before any code of ours runs. When the
// builder ticks "request administrator" the manifest resource of the finished EXE is therefore
// rewritten here. The XML text is edited in place instead of substituting a canned manifest, so
// dpiAware / dpiAwareness / longPathAware / supportedOS stay exactly as the stub declared them.
// ---------------------------------------------------------------------------
constexpr int kRtManifest = 24; // RT_MANIFEST; the macro is ANSI and cannot be passed to ...W APIs

// Index just past the </trustInfo> that belongs to the element starting at `from`.
size_t FindTrustInfoEnd(const std::string& xml, size_t from) {
    size_t open = xml.find('>', from);
    if (open == std::string::npos) return std::string::npos;
    if (xml[open - 1] == '/') return open + 1; // self-closing <trustInfo/>
    size_t close = xml.find("</trustInfo", open);
    if (close == std::string::npos) return std::string::npos;
    size_t gt = xml.find('>', close);
    return gt == std::string::npos ? std::string::npos : gt + 1;
}

std::string SetManifestLevel(std::string xml, bool requireAdmin) {
    // Drop whatever trustInfo is already there: it may declare asInvoker, and a manifest carrying
    // two requestedPrivileges blocks is rejected by the loader as a whole.
    for (;;) {
        size_t b = xml.find("<trustInfo");
        if (b == std::string::npos) break;
        size_t e = FindTrustInfoEnd(xml, b);
        if (e == std::string::npos) break;
        xml.erase(b, e - b);
    }
    if (!requireAdmin) return xml;

    static const char kBlock[] =
        "<trustInfo xmlns=\"urn:schemas-microsoft-com:asm.v3\"><security><requestedPrivileges>"
        "<requestedExecutionLevel level=\"requireAdministrator\" uiAccess=\"false\"/>"
        "</requestedPrivileges></security></trustInfo>";
    size_t close = xml.rfind("</assembly>");
    if (close == std::string::npos) return xml + kBlock;
    xml.insert(close, kBlock);
    return xml;
}

// Writes the resolved payload onto exePath.
bool ApplyStubResources(const std::wstring& exePath, ResPayload& res, bool requestAdmin, std::wstring& err) {
    const bool hasIcon = res.hasIcon;
    const bool hasVersion = res.hasVersion;
    if (!hasIcon && !hasVersion && !requestAdmin) return true;

    // Reuse the language the stub already uses for its own resources, and remove the old entries
    // first. Writing neutral-language copies next to the existing 0x0409 ones only creates a
    // shadow resource: FindResource (and therefore LoadImage / Explorer) keeps using the original.
    WORD lang = 0;
    std::vector<ResItem> oldGroups, oldIcons, oldVersions, oldManifests;
    ResItem manifestItem;
    std::string manifestXml;
    HMODULE stubMod = LoadLibraryExW(MakeLongPath(exePath).c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
    if (stubMod) {
        oldGroups = ScanResources(stubMod, RT_GROUP_ICON);
        oldIcons = ScanResources(stubMod, RT_ICON);
        oldVersions = ScanResources(stubMod, RT_VERSION);
        if (!oldGroups.empty()) lang = oldGroups.front().lang;
        else if (!oldIcons.empty()) lang = oldIcons.front().lang;
        else if (!oldVersions.empty()) lang = oldVersions.front().lang;
        if (requestAdmin) {
            oldManifests = ScanResources(stubMod, MAKEINTRESOURCEW(kRtManifest));
            if (!oldManifests.empty()) {
                // The manifest keeps its own name and language: it is usually a plain id 1 at the
                // same 0x0409, but nothing guarantees that.
                manifestItem = oldManifests.front();
                std::vector<uint8_t> raw;
                if (LoadResBlob(stubMod, MAKEINTRESOURCEW(kRtManifest), manifestItem.NameArg(), raw)) {
                    manifestXml.assign(raw.begin(), raw.end());
                }
            }
        }
        FreeLibrary(stubMod);
    }

    HANDLE hUpd = BeginUpdateResourceW(exePath.c_str(), FALSE);
    if (!hUpd) {
        err = exePath + L" (" + Win32ErrorText(GetLastError()) + L")";
        return false;
    }
    bool ok = true;
    auto drop = [&](LPCWSTR type, const std::vector<ResItem>& items) {
        for (auto& it : items) {
            // NULL payload removes the (type, name, language) entry.
            if (!UpdateResourceW(hUpd, type, it.NameArg(), it.lang, nullptr, 0)) ok = false;
        }
    };
    if (hasIcon) {
        drop(RT_GROUP_ICON, oldGroups);
        drop(RT_ICON, oldIcons);
    }
    if (hasVersion) drop(RT_VERSION, oldVersions);

    if (hasIcon) {
        for (auto& b : res.images) {
            if (!UpdateResourceW(hUpd, RT_ICON, MAKEINTRESOURCEW(b.id), lang, b.data.data(), (DWORD)b.data.size())) ok = false;
        }
        if (!UpdateResourceW(hUpd, RT_GROUP_ICON, MAKEINTRESOURCEW(1), lang, res.group.data(), (DWORD)res.group.size())) ok = false;
    }
    if (hasVersion) {
        if (!UpdateResourceW(hUpd, RT_VERSION, MAKEINTRESOURCEW(1), lang, res.version.data(), (DWORD)res.version.size())) ok = false;
    }
    if (requestAdmin) {
        // No manifest at all means the stub was built without one; start from a minimal assembly
        // instead of silently dropping the request.
        std::string xml = manifestXml;
        if (xml.empty()) {
            xml = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<assembly "
                  "xmlns=\"urn:schemas-microsoft-com:asm.v1\" manifestVersion=\"1.0\"></assembly>";
        }
        std::string patched = SetManifestLevel(std::move(xml), true);
        if (oldManifests.empty()) {
            manifestItem = ResItem{};
            manifestItem.named = false;
            manifestItem.id = 1;
            manifestItem.lang = lang ? lang : 0x0409;
        }
        if (!UpdateResourceW(hUpd, MAKEINTRESOURCEW(kRtManifest), manifestItem.NameArg(), manifestItem.lang,
                             patched.data(), (DWORD)patched.size())) ok = false;
    }
    DWORD lastErr = ok ? 0 : GetLastError();
    if (!EndUpdateResourceW(hUpd, FALSE)) {
        ok = false;
        lastErr = GetLastError();
    }
    if (!ok) {
        wchar_t buf[64];
        swprintf(buf, 64, L"resource update failed (%lu)", (unsigned long)lastErr);
        err = buf;
    }
    return ok;
}

// Decides where the package's icon and version properties come from. An explicit choice wins;
// anything left unset is inherited from the program that runs after extraction, which is what
// makes a package look like the program it installs. Non-PE launchers (.bat/.cmd) simply keep the
// stub's defaults, and a bad explicit choice is an error rather than a silent fallback.
bool PatchStubResources(const std::wstring& exePath, const std::wstring& iconPath, const std::wstring& versionPath,
                        const std::wstring& launcherPath, bool requestAdmin, std::wstring& err) {
    err.clear();
    ResPayload res;
    std::wstring detail;
    if (!iconPath.empty()) {
        bool ok = HasIcoExtension(iconPath) ? LoadIconFromIco(iconPath, res, detail) : LoadIconFromPe(iconPath, res, detail);
        if (!ok) {
            err = L"icon - " + detail;
            return false;
        }
    }
    if (!versionPath.empty() && !LoadVersionFromPe(versionPath, res, detail)) {
        err = L"version - " + detail;
        return false;
    }
    if ((!res.hasIcon || !res.hasVersion) && !launcherPath.empty() && IsPeFile(launcherPath)) {
        if (!res.hasIcon) LoadIconFromPe(launcherPath, res, detail); // fills group + images on success
        if (!res.hasVersion) {
            ResPayload fromLauncher;
            if (LoadVersionFromPe(launcherPath, fromLauncher, detail)) {
                res.hasVersion = true;
                res.version = std::move(fromLauncher.version);
            }
        }
    }
    return ApplyStubResources(exePath, res, requestAdmin, err);
}

} // namespace

bool ProbeResourceSource(const std::wstring& path, bool want_icon, std::wstring& errorDetail) {
    errorDetail.clear();
    ResPayload res;
    if (want_icon) {
        return HasIcoExtension(path) ? LoadIconFromIco(path, res, errorDetail) : LoadIconFromPe(path, res, errorDetail);
    }
    return LoadVersionFromPe(path, res, errorDetail);
}

// ---------------------------------------------------------------------------
// LZMA encoding
//
// The 7-Zip SDK pulls plain data through ISeqInStream and pushes compressed bytes through
// ISeqOutStream, so files are streamed in 64 KiB chunks: nothing has to be buffered whole, and
// the progress callback keeps firing while the encoder runs. When the source is a PE image the
// x86 BCJ converter runs first, which is what makes executables compress so much better.
// ---------------------------------------------------------------------------

namespace {

struct LzEncoder;

// Where one file ended up inside a solid stream.
struct SolidFile {
    uint64_t offset = 0;
    uint64_t size = 0;
    uint32_t crc32 = 0;
    bool bcj = false;
};

// The SDK only hands the callbacks a pointer to the interface object, so each interface sits at
// offset 0 of a small hook that also stores the owning encoder: recovering it stays a plain cast.
struct LzInHook {
    ISeqInStream vt{};
    LzEncoder* owner = nullptr;
};
struct LzOutHook {
    ISeqOutStream vt{};
    LzEncoder* owner = nullptr;
};

struct LzEncoder {
    LzInHook in_hook;
    LzOutHook out_hook;

    HANDLE src = INVALID_HANDLE_VALUE;
    HANDLE dst = INVALID_HANDLE_VALUE;
    std::vector<uint8_t> buf;
    // buf[0..pending) has been converted and still has to be handed to the encoder; the filter's
    // undecided tail follows it at buf[carry_at..carry_at + carry) and is moved to the front only
    // once the pending bytes are gone.
    size_t carry = 0;
    size_t carry_at = 0;
    size_t pending = 0;
    size_t pending_pos = 0;
    bool finished = false;
    bool bcj = false;
    BcjFilter filter;
    bool io_error = false;
    DWORD win_err = 0;
    // Which side the I/O failure came from. The encoder reads the source and writes the output
    // through the same code path, so without this an unreadable source file is reported as a
    // failure to write the package - pointing the user at the wrong file.
    PackError src_code = PackError::None;
    std::wstring bad_file;   // relative name of the source that failed, for the message
    bool canceled = false;
    uint32_t crc = 0;
    uint64_t raw_done = 0;
    uint64_t written = 0;
    std::function<bool(uint64_t)> tick; // gets the live plain-byte count, returns false to cancel

    // Solid mode: instead of one handle the encoder walks a list of files and concatenates them
    // into a single stream. BCJ is applied per file, so a text file is never x86-filtered just
    // because an .exe happens to sit next to it in the concatenation.
    bool solid = false;
    const std::vector<RawItem>* files = nullptr;
    const std::vector<size_t>* order = nullptr;
    std::vector<SolidFile>* info = nullptr;
    size_t seg = 0;          // index into *order of the file currently open
    bool seg_open = false;
    uint64_t seg_raw = 0;    // plain bytes read from the current file
    uint64_t raw_base = 0;   // plain bytes in the files before the current one
    std::wstring* cur = nullptr;   // name of the file being read, for progress reporting
};

enum FillResult { kFillError = -1, kFillEof = 0, kFillData = 1 };

// Closes the file that just ended, records where it landed in the stream, and opens the next one.
// Returns false once the list is exhausted.
bool LzSolidAdvance(LzEncoder& e) {
    if (e.seg_open) {
        SolidFile& s = (*e.info)[e.seg];
        s.offset = e.raw_base;
        s.size = e.seg_raw;
        s.crc32 = e.crc;
        s.bcj = e.bcj;
        e.raw_base += e.seg_raw;
        e.seg_open = false;
        ++e.seg;
    }
    if (e.src != INVALID_HANDLE_VALUE) {
        CloseHandle(e.src);
        e.src = INVALID_HANDLE_VALUE;
    }
    while (e.seg < e.order->size()) {
        const RawItem& f = (*e.files)[(*e.order)[e.seg]];
        e.src = CreateFileW(MakeLongPath(f.full).c_str(), GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (e.src == INVALID_HANDLE_VALUE) {
            e.io_error = true;
            e.win_err = GetLastError();
            e.src_code = PackError::InputOpen;
            e.bad_file = f.rel;
            return false;
        }
        e.bcj = IsPeCodecName(f.rel);
        e.filter.Init(true);
        e.seg_raw = 0;
        e.crc = 0;
        e.seg_open = true;
        if (e.cur) *e.cur = f.rel;
        return true;
    }
    e.finished = true;
    return false;
}

FillResult LzFillChunk(LzEncoder& e) {
    if (e.finished) return kFillEof;
    if (e.tick && !e.tick(e.raw_done)) {
        e.canceled = true;
        return kFillError;
    }
    if (e.src == INVALID_HANDLE_VALUE) {
        if (!e.solid || !LzSolidAdvance(e)) return kFillEof;
    }
    const size_t cap = kChunk + 64;
    if (e.buf.size() < cap) e.buf.resize(cap);
    // Safe only now: every converted byte before the tail has already been copied out by LzRead.
    if (e.carry > 0 && e.carry_at > 0) {
        memmove(e.buf.data(), e.buf.data() + e.carry_at, e.carry);
        e.carry_at = 0;
    }
    DWORD got = 0;
    if (!ReadFile(e.src, e.buf.data() + e.carry, kChunk, &got, nullptr)) {
        e.io_error = true;
        e.win_err = GetLastError();
        e.src_code = PackError::ReadFailed;
        if (e.solid && e.files && e.order && e.seg < e.order->size())
            e.bad_file = (*e.files)[(*e.order)[e.seg]].rel;
        return kFillError;
    }
    if (got == 0) {
        // End of this source. Hand the filter's undecided tail over untouched first; the next call
        // comes back here and moves on to the following file (or finishes the stream).
        if (e.carry > 0) {
            e.pending = e.carry;
            e.pending_pos = 0;
            e.carry = 0;
            e.carry_at = 0;
            return kFillData;
        }
        if (!e.solid) {
            e.finished = true;
            return kFillEof;
        }
        // LzSolidAdvance closes the finished handle itself.
        return LzSolidAdvance(e) ? kFillData : kFillEof;
    }
    e.crc = (uint32_t)mz_crc32(e.crc, e.buf.data() + e.carry, got);
    e.raw_done += got;
    e.seg_raw += got;
    const size_t total = e.carry + got;
    const size_t done = e.bcj ? e.filter.Convert(e.buf.data(), total) : total;
    e.pending = done;
    e.pending_pos = 0;
    e.carry = total - done;
    e.carry_at = done;
    return kFillData;
}

SRes LzRead(const ISeqInStream* p, void* data, size_t* size) {
    LzEncoder* e = ((const LzInHook*)p)->owner;
    uint8_t* dst = (uint8_t*)data;
    const size_t want = *size;
    size_t got = 0;
    while (got < want) {
        if (e->pending_pos < e->pending) {
            size_t n = want - got;
            if (n > e->pending - e->pending_pos) n = e->pending - e->pending_pos;
            memcpy(dst + got, e->buf.data() + e->pending_pos, n);
            e->pending_pos += n;
            got += n;
            continue;
        }
        const FillResult f = LzFillChunk(*e);
        if (f == kFillError) {
            *size = 0;
            return SZ_ERROR_READ;
        }
        if (f == kFillEof) break;
    }
    *size = got;
    return SZ_OK;
}

size_t LzWrite(const ISeqOutStream* p, const void* data, size_t size) {
    LzEncoder* e = ((const LzOutHook*)p)->owner;
    if (!WriteFileAll(e->dst, data, (DWORD)size)) {
        e->io_error = true;
        e->win_err = GetLastError();
        return 0;
    }
    e->written += size;
    return size;
}

struct LzOutcome {
    bool ok = false;
    bool canceled = false;
    bool io_error = false;
    bool mem_error = false;
    DWORD win_err = 0;
    PackError src_code = PackError::None;  // set only when the failure was on the source side
    std::wstring bad_file;
    uint64_t comp = 0;   // payload bytes, plus the 5 property bytes when they were written
    uint32_t crc = 0;
    Byte props[kLzmaPropsSize] = { 0 };
};

// Runs the encoder over the source(s) the LzEncoder was set up with. When write_props is set the 5
// property bytes go to dst before the stream, which is what a standalone per-file entry expects; a
// solid stream carries them in its SolidHead instead.
LzOutcome LzEncodeCore(LzEncoder& e, uint64_t dictHint, Compression level, bool write_props) {
    LzOutcome out;
    e.filter.Init(true);
    e.in_hook.owner = &e;
    e.out_hook.owner = &e;
    e.in_hook.vt.Read = LzRead;
    e.out_hook.vt.Write = LzWrite;

    const LzmaPreset preset = LzmaPresetFor(level);
    CLzmaEncProps props;
    LzmaEncProps_Init(&props);
    props.level = (level == Compression::Maximum) ? 9 : 7;
    props.dictSize = LzmaDictFor(dictHint, preset.dict);
    props.fb = preset.fast_bytes;
    props.algo = 1;         // normal: optimal parse
    props.btMode = 1;       // binary tree match finder
    props.numHashBytes = 4;
    props.lc = 3;
    props.lp = 0;
    props.pb = 2;
    props.writeEndMark = 1; // the extractor relies on the end marker to know where the stream stops
    props.numThreads = 1;   // a single thread keeps memory and the stub build simple

    CLzmaEncHandle enc = LzmaEnc_Create(&g_Alloc);
    if (!enc) {
        out.mem_error = true;
        return out;
    }
    bool ok = LzmaEnc_SetProps(enc, &props) == SZ_OK;
    Byte propBytes[kLzmaPropsSize];
    SizeT propSize = kLzmaPropsSize;
    if (ok) {
        ok = LzmaEnc_WriteProperties(enc, propBytes, &propSize) == SZ_OK && propSize == kLzmaPropsSize;
    }
    if (ok) {
        memcpy(out.props, propBytes, kLzmaPropsSize);
        if (write_props && !WriteFileAll(e.dst, propBytes, (DWORD)propSize)) {
            e.io_error = true;
            e.win_err = GetLastError();
            ok = false;
        } else if (write_props) {
            e.written = propSize;
        }
    }
    if (ok) {
        const SRes r = LzmaEnc_Encode(enc, &e.out_hook.vt, &e.in_hook.vt, nullptr, &g_Alloc, &g_BigAlloc);
        if (r != SZ_OK) {
            ok = false;
            if (r == SZ_ERROR_MEM) out.mem_error = true;
        }
    }
    LzmaEnc_Destroy(enc, &g_Alloc, &g_BigAlloc);

    out.canceled = e.canceled;
    out.io_error = e.io_error;
    if (e.io_error) out.win_err = e.win_err;
    out.src_code = e.src_code;
    out.bad_file = e.bad_file;
    out.crc = e.crc;
    out.comp = e.written;
    out.ok = ok && !e.canceled && !e.io_error;
    return out;
}

// Writes [5-byte LZMA properties][compressed stream] at the current position of dst.
LzOutcome LzmaEncode(HANDLE src, HANDLE dst, uint64_t fileSize, Compression level, bool bcj,
                     const std::function<bool(uint64_t)>& tick) {
    LzEncoder e;
    e.src = src;
    e.dst = dst;
    e.bcj = bcj;
    e.tick = tick;
    return LzEncodeCore(e, fileSize, level, true);
}

// Already-compressed content (JPEG, MP4, ZIP, an .exe that was packed before) does not shrink under
// LZMA: it grows by the coder's overhead, which on a 100 KB random blob is a very measurable 1.4 %.
// Such files are therefore kept verbatim beside the stream instead of inside it. The probe feeds a
// few windows of the file to the real encoder at its cheapest setting: any gain at all at level 1
// means the file belongs in the stream, and the verdict is reached long before the file ends.
bool LooksIncompressible(const std::wstring& full, uint64_t size) {
    constexpr uint64_t kMinProbe = 8 * 1024;  // smaller files: the framing cost dominates anyway
    constexpr size_t kSample = 32 * 1024;
    if (size < kMinProbe) return false;

    Handle h(CreateFileW(MakeLongPath(full).c_str(), GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!h.valid()) return false;             // unreadable: let the encoder report the real error

    std::vector<uint8_t> src;
    src.reserve(kSample * 3);
    // Three disjoint windows: overlapping ones would look compressible to the encoder simply
    // because they repeat each other, and a file would be sent through the stream for nothing.
    const size_t win = (size_t)((size / 3 < kSample) ? (size / 3) : kSample);
    std::vector<uint8_t> buf(win);
    const uint64_t starts[3] = { 0, size / 2 - win / 2, size - win };
    for (uint64_t start : starts) {
        if (!SetFilePointer64(h.h, start)) return false;
        DWORD got = 0;
        if (!ReadFile(h.h, buf.data(), (DWORD)win, &got, nullptr) || got == 0) break;
        AppendBytes(src, buf.data(), got);
    }
    if (src.empty()) return false;

    CLzmaEncProps props;
    LzmaEncProps_Init(&props);
    props.level = 1;
    props.dictSize = (UInt32)src.size();
    props.fb = 32;
    props.algo = 0;          // fast mode: the probe only needs a verdict, not a small output
    props.btMode = 1;
    props.numHashBytes = 4;
    props.lc = 3;
    props.lp = 0;
    props.pb = 2;
    props.numThreads = 1;

    CLzmaEncHandle enc = LzmaEnc_Create(&g_Alloc);
    if (!enc) return false;
    bool stored = false;
    if (LzmaEnc_SetProps(enc, &props) == SZ_OK) {
        const size_t cap = src.size() + src.size() / 16 + 4096;
        std::vector<uint8_t> dst(cap);
        SizeT destLen = (SizeT)cap;
        if (LzmaEnc_MemEncode(enc, dst.data(), &destLen, src.data(), (SizeT)src.size(), 0, nullptr,
                              &g_Alloc, &g_BigAlloc) == SZ_OK) {
            // A gain of a fraction of a percent is not worth the bookkeeping, so anything that
            // fails to reach a 1 % saving is treated as already packed.
            stored = destLen >= src.size() - src.size() / 100;
        }
    }
    LzmaEnc_Destroy(enc, &g_Alloc, &g_BigAlloc);
    return stored;
}

// Concatenates the files listed by order into one stream. info ends up parallel to that order, so
// info[k] describes the file at order[k] regardless of how many bytes the filter held back.
LzOutcome LzmaEncodeSolid(HANDLE dst, const std::vector<RawItem>& files, const std::vector<size_t>& order,
                          uint64_t totalRaw, Compression level, std::vector<SolidFile>& info,
                          std::wstring* cur, const std::function<bool(uint64_t)>& tick) {
    LzEncoder e;
    e.dst = dst;
    e.tick = tick;
    e.solid = true;
    e.files = &files;
    e.order = &order;
    e.info = &info;
    e.cur = cur;
    info.assign(order.size(), SolidFile());
    return LzEncodeCore(e, totalRaw, level, false);
}

} // namespace

bool ScanFolder(const std::wstring& folder, FolderStats& out, std::wstring& errorDetail) {
    out = FolderStats();
    errorDetail.clear();
    std::wstring root = NormalizePath(folder);
    if (root.empty() || !IsDirectory(root)) {
        errorDetail = folder;
        return false;
    }
    std::vector<RawItem> dirs, files;
    int skipped = 0, junk = 0;
    if (!Enumerate(root, dirs, files, skipped, junk, errorDetail)) return false;
    out.files = (int)files.size();
    out.dirs = (int)dirs.size();
    out.skipped = skipped;
    out.junk = junk;
    for (auto& f : files) out.bytes += f.size;
    // Suggest a launcher: prefer a root-level .exe, then any .exe; ignore uninstaller-like names.
    std::wstring nested;
    for (auto& f : files) {
        if (f.rel.size() < 4) continue;
        std::wstring ext = ToLower(f.rel.substr(f.rel.size() - 4));
        if (ext != L".exe") continue;
        std::wstring low = ToLower(BaseName(f.rel));
        if (low.find(L"unins") != std::wstring::npos) continue;
        if (f.rel.find(L'\\') == std::wstring::npos) { out.suggested_exe = f.rel; break; }
        if (nested.empty()) nested = f.rel;
    }
    if (out.suggested_exe.empty()) out.suggested_exe = nested;
    return true;
}

PackResult PackBuild(const PackOptions& opt, const void* stub_data, size_t stub_size,
                     PackProgressCallback cb, void* user) {
    PackResult res;
    const uint64_t startTick = GetTickCount64();

    auto fail = [&](PackError code, const std::wstring& detail) -> PackResult {
        res.error = code;
        res.detail = detail;
        res.seconds = (double)(GetTickCount64() - startTick) / 1000.0;
        return res;
    };

    if (!stub_data || stub_size == 0) return fail(PackError::NoStub, L"");

    // The extractor decides which Windows can open the result, so the stub has to be the build the
    // requested architecture calls for. Dual deliberately uses the 32-bit one: it is the only build
    // that also runs on a 32-bit machine, and it is what picks between the two launchers there.
    const bool want32 = opt.arch != Arch::X64;
    if (PeMachine(stub_data, stub_size) != (want32 ? kMachineI386 : kMachineAmd64)) {
        return fail(PackError::StubArchMismatch, want32 ? L"x86" : L"x64");
    }

    std::wstring source = NormalizePath(opt.source_dir);
    if (source.empty() || !IsDirectory(source)) return fail(PackError::SourceMissing, opt.source_dir);

    std::wstring output = NormalizePath(opt.output_file);
    if (output.empty() || BaseName(output).empty()) return fail(PackError::OutputCreate, opt.output_file);
    if (IsPathInside(output, source)) return fail(PackError::OutputInSource, output);

    std::wstring runPath = NormalizeRunPath(Trim(opt.run_path));
    if (!runPath.empty()) {
        if (!IsSafeRelativeRunPath(runPath)) return fail(PackError::InvalidRun, runPath);
        std::wstring runFull = JoinPath(source, runPath);
        if (!PathExists(runFull) || IsDirectory(runFull)) return fail(PackError::InvalidRun, runPath);
    }

    // A dual-arch package names two launchers and each is used on half the machines, so both have to
    // be there: the alternative is a package that extracts fine and then fails to start on exactly
    // the systems it was built to support. Missing either one is reported as the path that is wrong.
    std::wstring run64Path;
    if (opt.arch == Arch::Dual) {
        if (runPath.empty()) return fail(PackError::InvalidRun, L"");
        run64Path = NormalizeRunPath(Trim(opt.run_path_x64));
        if (run64Path.empty()) return fail(PackError::InvalidRun, L"");
        if (!IsSafeRelativeRunPath(run64Path)) return fail(PackError::InvalidRun, run64Path);
        std::wstring run64Full = JoinPath(source, run64Path);
        if (!PathExists(run64Full) || IsDirectory(run64Full)) return fail(PackError::InvalidRun, run64Path);
    }

    // An explicit icon / version source has to exist and actually contain what was promised before
    // anything is written, so a wrong choice is reported up front instead of after the compression.
    std::wstring iconFile = Trim(opt.icon_file);
    if (!iconFile.empty()) {
        iconFile = NormalizePath(iconFile);
        if (!PathExists(iconFile) || IsDirectory(iconFile)) return fail(PackError::InvalidIcon, opt.icon_file);
        std::wstring detail;
        if (!ProbeResourceSource(iconFile, true, detail)) return fail(PackError::InvalidIcon, detail);
    }
    std::wstring versionFile = Trim(opt.version_source);
    if (!versionFile.empty()) {
        versionFile = NormalizePath(versionFile);
        if (!PathExists(versionFile) || IsDirectory(versionFile)) return fail(PackError::InvalidVersion, opt.version_source);
        std::wstring detail;
        if (!ProbeResourceSource(versionFile, false, detail)) return fail(PackError::InvalidVersion, detail);
    }

    std::vector<RawItem> dirs, files;
    int skipped = 0, junk = 0;
    std::wstring enumErr;
    if (!Enumerate(source, dirs, files, skipped, junk, enumErr)) return fail(PackError::SourceMissing, enumErr);
    if (files.empty()) return fail(PackError::SourceEmpty, source);

    std::wstring packageName = Trim(opt.package_name);
    if (packageName.empty()) packageName = FileStem(output);

    uint64_t totalRaw = 0;
    for (auto& f : files) totalRaw += f.size;
    const uint64_t totalFiles = files.size();

    std::string targetU8 = WideToUtf8(MakeAbsolutePath(Trim(opt.target_dir)));
    std::string runU8 = WideToUtf8(runPath);
    std::string argsU8 = WideToUtf8(opt.run_args);
    std::string nameU8 = WideToUtf8(packageName);
    std::string nameEnU8 = WideToUtf8(Trim(opt.package_name_en));
    std::string run64U8 = WideToUtf8(run64Path);

    ConfigHead ch{};
    ch.target_len = (uint32_t)targetU8.size();
    ch.run_len = (uint32_t)runU8.size();
    ch.args_len = (uint32_t)argsU8.size();
    ch.name_len = (uint32_t)nameU8.size();
    // One bit per behaviour the author ticked. A stub that predates a bit simply ignores it, so
    // adding options never needs a format version bump.
    ch.flags = 0;
    if (!runPath.empty()) ch.flags |= kConfigRunAfter;
    if (!opt.overwrite) ch.flags |= kConfigKeepExisting;
    if (opt.hide_files) ch.flags |= kConfigHideFiles;
    if (opt.hide_dir) ch.flags |= kConfigHideDir;
    // Deleting after the run needs a program whose exit the stub can wait for.
    if (!runPath.empty() && opt.delete_after_run) ch.flags |= kConfigDeleteAfterRun;
    if (opt.silent) ch.flags |= kConfigSilent;
    // Shortcuts need something to point at; without a program to run there is nothing to link.
    // They are also dropped when the extraction is deleted afterwards, because the link would then
    // point at a path that no longer exists. The GUI greys those two boxes out for the same reason;
    // repeating the rule here keeps the promise for every other caller as well.
    const bool linkable = !runPath.empty() && !opt.delete_after_run;
    if (linkable && opt.desktop_shortcut) ch.flags |= kConfigDesktopShortcut;
    if (linkable && opt.start_menu_shortcut) ch.flags |= kConfigStartMenuShortcut;
    // Which build of the extractor went into this file. The stub reads it back to know whether it
    // should hand over to the 64-bit launcher; leaving it clear means a plain 64-bit package.
    if (opt.arch == Arch::X86) ch.flags |= kConfigArchX86;
    else if (opt.arch == Arch::Dual) ch.flags |= kConfigArchDual;
    ch.name_en_len = (uint32_t)nameEnU8.size();
    ch.run64_len = (uint32_t)run64U8.size();

    std::vector<uint8_t> config;
    AppendBytes(config, &ch, sizeof(ch));
    AppendBytes(config, targetU8.data(), targetU8.size());
    AppendBytes(config, runU8.data(), runU8.size());
    AppendBytes(config, argsU8.data(), argsU8.size());
    AppendBytes(config, nameU8.data(), nameU8.size());
    AppendBytes(config, nameEnU8.data(), nameEnU8.size());
    AppendBytes(config, run64U8.data(), run64U8.size());

    std::wstring outParent = DirName(output);
    if (!outParent.empty() && !EnsureDirectoryTree(outParent)) {
        return fail(PackError::OutputCreate, output + L" (" + Win32ErrorText(GetLastError()) + L")");
    }

    std::wstring tempPath = output + L"." + FormatInt(GetCurrentProcessId()) + L".tmp";
    Handle out(CreateFileW(MakeLongPath(tempPath).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!out.valid()) {
        DWORD e = GetLastError();
        return fail(PackError::OutputCreate, output + L" (" + Win32ErrorText(e) + L")");
    }

    auto cleanupFail = [&](PackError code, const std::wstring& detail) -> PackResult {
        out.Close();
        DeleteFileW(MakeLongPath(tempPath).c_str());
        return fail(code, detail);
    };

    // 1) Stub executable
    if (!WriteFileAll(out.h, stub_data, (DWORD)stub_size)) {
        DWORD e = GetLastError();
        return cleanupFail(PackError::WriteFailed, Win32ErrorText(e));
    }
    out.Close();

    // 1b) Icon, version properties and the elevation level. An explicit choice wins, the rest is
    // inherited from the program configured to run after extraction.
    if (!iconFile.empty() || !versionFile.empty() || !runPath.empty() || opt.request_admin) {
        std::wstring resErr;
        std::wstring launcher = runPath.empty() ? std::wstring() : JoinPath(source, runPath);
        if (!PatchStubResources(tempPath, iconFile, versionFile, launcher, opt.request_admin, resErr)) {
            DeleteFileW(MakeLongPath(tempPath).c_str());
            return fail(PackError::ResourcePatch, resErr);
        }
    }

    // Reopen the patched stub. Resource updates rewrite the section table, so the stub may have
    // grown or shrunk: always append at the real end of the file, then sanity-check the PE header.
    out.h = CreateFileW(MakeLongPath(tempPath).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (!out.valid()) {
        DWORD e = GetLastError();
        DeleteFileW(MakeLongPath(tempPath).c_str());
        return fail(PackError::OutputCreate, output + L" (" + Win32ErrorText(e) + L")");
    }
    uint64_t archiveOffset = GetFileSize64(out.h);
    unsigned char mz[2] = { 0, 0 };
    DWORD mzRead = 0;
    bool headerOk = archiveOffset > stub_size / 2 && SetFilePointer64(out.h, 0) &&
                    ReadFile(out.h, mz, 2, &mzRead, nullptr) && mzRead == 2 && mz[0] == 'M' && mz[1] == 'Z';
    if (!headerOk) {
        // The patched stub does not begin with "MZ" any more: the resource update truncated it, or
        // the stub that was handed in was never a PE image. None of the calls above failed, so
        // GetLastError here would report an unrelated, much older error; the honest answer is that
        // the built-in extractor is unusable, which is what NoStub already tells the user.
        return cleanupFail(PackError::NoStub, L"");
    }
    if (!SetFilePointer64(out.h, archiveOffset)) {
        DWORD e = GetLastError();
        return cleanupFail(PackError::WriteFailed, Win32ErrorText(e));
    }

    // 2) Header placeholder + config
    ArchiveHeader header{};
    if (!WriteFileAll(out.h, &header, sizeof(header)) || !WriteFileAll(out.h, config.data(), (DWORD)config.size())) {
        DWORD e = GetLastError();
        return cleanupFail(PackError::WriteFailed, Win32ErrorText(e));
    }
    const uint64_t dataOffsetRel = sizeof(ArchiveHeader) + config.size();
    uint64_t current = archiveOffset + dataOffsetRel; // absolute file position

    std::vector<uint8_t> inBuf(kChunk), outBuf(kChunk);
    std::vector<uint8_t> meta;
    meta.reserve((dirs.size() + files.size()) * 64 + 256);

    // Directory metadata first
    for (auto& d : dirs) {
        MetaEntry me{};
        me.type = kEntryDir;
        me.flags = 0;
        std::string u8 = WideToUtf8(d.rel);
        if (u8.size() > 0xFFFF) return cleanupFail(PackError::Other, d.rel);
        me.name_len = (uint16_t)u8.size();
        me.attributes = d.attrs;
        me.mtime = d.mtime;
        AppendBytes(meta, &me, sizeof(me));
        AppendBytes(meta, u8.data(), u8.size());
    }

    uint64_t rawDone = 0;
    int filesDone = 0;
    uint64_t lastTick = 0;
    uint64_t totalComp = 0;
    const bool useLzma = opt.compression != Compression::Fast;
    const bool solid = useLzma;
    bool usedLzma = false;

    auto emitProgress = [&](const std::wstring& cur, bool force) -> bool {
        if (!cb) return true;
        uint64_t now = GetTickCount64();
        if (!force && now - lastTick < 33) return true;
        lastTick = now;
        PackProgress p;
        p.files_done = filesDone;
        p.files_total = (int)totalFiles;
        p.raw_done = rawDone;
        p.raw_total = totalRaw;
        p.current_file = cur;
        if (totalRaw > 0) {
            uint64_t v = rawDone >= totalRaw ? 1000 : (rawDone * 1000) / totalRaw;
            p.permille = (int)v;
        } else {
            p.permille = (int)((uint64_t)filesDone * 1000 / totalFiles);
        }
        if (p.permille > 1000) p.permille = 1000;
        return cb(p, user);
    };

    if (!emitProgress(L"", true)) return cleanupFail(PackError::Canceled, L"");

    // 3) File data + metadata
    if (solid) {
        // One shared stream for the whole folder. Files are sorted by extension first: neighbours
        // with the same kind of content share the dictionary window, and that is where nearly all
        // of the gain over per-file compression comes from. The metadata table is written in the
        // very same order, so the extractor can simply walk it while it decodes.
        // Split the folder in two: files LZMA can actually shrink go into the shared stream, files
        // that are already packed are copied verbatim into a region that follows the stream.
        std::vector<size_t> order, verbatim;
        order.reserve(files.size());
        for (size_t i = 0; i < files.size(); ++i) {
            if (LooksIncompressible(files[i].full, files[i].size)) verbatim.push_back(i);
            else order.push_back(i);
        }
        auto extOf = [](const std::wstring& rel) -> std::wstring {
            size_t dot = rel.find_last_of(L'.');
            size_t sep = rel.find_last_of(L"\\/");
            if (dot == std::wstring::npos) return std::wstring();
            if (sep != std::wstring::npos && dot < sep) return std::wstring();
            return ToLower(rel.substr(dot));
        };
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            std::wstring ea = extOf(files[a].rel), eb = extOf(files[b].rel);
            if (ea != eb) return ea < eb;
            return files[a].rel < files[b].rel;
        });

        SolidHead sh{};
        sh.magic = kSolidMagic;
        sh.codec = kSolidLzma;
        if (!WriteFileAll(out.h, &sh, sizeof(sh))) {
            DWORD e = GetLastError();
            return cleanupFail(PackError::WriteFailed, Win32ErrorText(e));
        }
        const uint64_t payloadStart = archiveOffset + dataOffsetRel + sizeof(SolidHead);

        std::vector<SolidFile> info;
        std::wstring curName;
        uint64_t streamRaw = 0;
        if (order.empty()) {
            // Every file was already packed, so there is no stream to write at all.
            sh.codec = kSolidStored;
        } else {
            LzOutcome lo = LzmaEncodeSolid(out.h, files, order, totalRaw, opt.compression, info, &curName,
                                           [&](uint64_t live) {
                                               rawDone = live;
                                               return emitProgress(curName, false);
                                           });
            if (lo.canceled) return cleanupFail(PackError::Canceled, L"");
            if (lo.io_error) {
                if (lo.src_code != PackError::None) {
                    // The source moved or was locked while the build ran. Name it, so the user knows
                    // which file to close rather than hunting the output folder.
                    return cleanupFail(lo.src_code, lo.bad_file + L" (" + Win32ErrorText(lo.win_err) + L")");
                }
                return cleanupFail(PackError::WriteFailed, Win32ErrorText(lo.win_err));
            }
            if (!lo.ok) return cleanupFail(PackError::CompressFailed, L"");
            // The real sizes are what the encoder actually read, so a folder that changed mid-build
            // still produces a consistent archive.
            for (auto& sf : info) streamRaw += sf.size;
            sh.props_size = (uint16_t)kLzmaPropsSize;
            memcpy(sh.props, lo.props, kLzmaPropsSize);
            sh.comp_size = lo.comp;
            usedLzma = true;
        }
        const uint64_t payloadSize = sh.comp_size;
        sh.uncomp_size = streamRaw;

        // Verbatim region: byte-for-byte copies, addressed from the end of the stream.
        std::vector<SolidFile> vinfo(verbatim.size());
        uint64_t rawBase = 0;
        for (size_t k = 0; k < verbatim.size(); ++k) {
            const RawItem& f = files[verbatim[k]];
            Handle in(CreateFileW(MakeLongPath(f.full).c_str(), GENERIC_READ,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
            if (!in.valid()) {
                DWORD e = GetLastError();
                return cleanupFail(PackError::InputOpen, f.rel + L" (" + Win32ErrorText(e) + L")");
            }
            uint32_t crc = 0;
            uint64_t copied = 0;
            for (;;) {
                DWORD got = 0;
                if (!ReadFile(in.h, inBuf.data(), (DWORD)inBuf.size(), &got, nullptr)) {
                    DWORD e = GetLastError();
                    return cleanupFail(PackError::ReadFailed, f.rel + L" (" + Win32ErrorText(e) + L")");
                }
                if (got == 0) break;
                if (!WriteFileAll(out.h, inBuf.data(), got)) {
                    DWORD e = GetLastError();
                    return cleanupFail(PackError::WriteFailed, f.rel + L" (" + Win32ErrorText(e) + L")");
                }
                crc = (uint32_t)mz_crc32(crc, inBuf.data(), got);
                copied += got;
                rawDone = streamRaw + rawBase + copied;
                if (!emitProgress(f.rel, false)) return cleanupFail(PackError::Canceled, L"");
            }
            vinfo[k].offset = rawBase;
            vinfo[k].size = copied;
            vinfo[k].crc32 = crc;
            rawBase += copied;
        }

        const uint64_t afterData = payloadStart + payloadSize + rawBase;
        if (!SetFilePointer64(out.h, archiveOffset + dataOffsetRel) ||
            !WriteFileAll(out.h, &sh, sizeof(sh)) || !SetFilePointer64(out.h, afterData)) {
            DWORD e = GetLastError();
            return cleanupFail(PackError::WriteFailed, Win32ErrorText(e));
        }
        current = afterData;
        totalComp = sizeof(SolidHead) + payloadSize + rawBase;
        totalRaw = streamRaw + rawBase;

        // Stream entries first, in the order they were concatenated; then the verbatim ones.
        for (size_t k = 0; k < order.size(); ++k) {
            const RawItem& f = files[order[k]];
            const SolidFile& sf = info[k];
            MetaEntry me{};
            me.type = kEntryFile;
            me.flags = sf.bcj ? kEntryBcj : 0;
            std::string u8 = WideToUtf8(f.rel);
            if (u8.size() > 0xFFFF) return cleanupFail(PackError::Other, f.rel);
            me.name_len = (uint16_t)u8.size();
            me.attributes = f.attrs;
            me.mtime = f.mtime;
            me.offset = sf.offset;
            me.comp_size = 0;
            me.uncomp_size = sf.size;
            me.crc32 = sf.crc32;
            AppendBytes(meta, &me, sizeof(me));
            AppendBytes(meta, u8.data(), u8.size());
        }
        for (size_t k = 0; k < verbatim.size(); ++k) {
            const RawItem& f = files[verbatim[k]];
            const SolidFile& vf = vinfo[k];
            MetaEntry me{};
            me.type = kEntryFile;
            me.flags = kEntrySolidRaw;
            std::string u8 = WideToUtf8(f.rel);
            if (u8.size() > 0xFFFF) return cleanupFail(PackError::Other, f.rel);
            me.name_len = (uint16_t)u8.size();
            me.attributes = f.attrs;
            me.mtime = f.mtime;
            me.offset = vf.offset;
            me.comp_size = vf.size;
            me.uncomp_size = vf.size;
            me.crc32 = vf.crc32;
            AppendBytes(meta, &me, sizeof(me));
            AppendBytes(meta, u8.data(), u8.size());
        }
        filesDone = (int)files.size();
        rawDone = totalRaw;
        if (!emitProgress(L"", true)) return cleanupFail(PackError::Canceled, L"");
    } else for (auto& f : files) {
        Handle in(CreateFileW(MakeLongPath(f.full).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!in.valid()) {
            DWORD e = GetLastError();
            return cleanupFail(PackError::InputOpen, f.rel + L" (" + Win32ErrorText(e) + L")");
        }
        uint64_t fileSize = GetFileSize64(in.h);
        // Keep progress totals accurate if the folder changed after enumeration. Either direction is
        // possible, so the delta is signed; the unsigned sum stays correct because the running total
        // is never smaller than the size that is being replaced.
        if (fileSize != f.size) {
            totalRaw = (uint64_t)((int64_t)totalRaw + ((int64_t)fileSize - (int64_t)f.size));
            f.size = fileSize;
        }

        const uint64_t entryOffsetRel = current - archiveOffset;
        uint64_t compSize = 0;
        uint32_t crc = 0;
        uint8_t entryFlags = kEntryStored;

        if (fileSize > 0 && useLzma) {
            const bool bcj = IsPeCodecName(f.rel);
            const uint64_t rawBase = rawDone;
            LzOutcome lo = LzmaEncode(in.h, out.h, fileSize, opt.compression, bcj, [&](uint64_t live) {
                rawDone = rawBase + live;
                return emitProgress(f.rel, false);
            });
            rawDone = rawBase + fileSize;
            if (lo.canceled) return cleanupFail(PackError::Canceled, L"");
            if (lo.io_error) {
                return cleanupFail(PackError::WriteFailed, f.rel + L" (" + Win32ErrorText(lo.win_err) + L")");
            }
            if (!lo.ok) return cleanupFail(PackError::CompressFailed, f.rel);
            compSize = lo.comp;
            crc = lo.crc;
            entryFlags = bcj ? kEntryLzmaBcj : kEntryLzma;
        } else if (fileSize > 0) {
            mz_stream s{};
            if (mz_deflateInit2(&s, 9, MZ_DEFLATED, -MZ_DEFAULT_WINDOW_BITS, 9, MZ_DEFAULT_STRATEGY) != MZ_OK) {
                return cleanupFail(PackError::CompressFailed, f.rel);
            }
            bool eof = false, streamEnd = false, ioError = false, canceled = false;
            DWORD lastErr = 0;
            while (!streamEnd) {
                if (s.avail_in == 0 && !eof) {
                    DWORD got = 0;
                    if (!ReadFile(in.h, inBuf.data(), kChunk, &got, nullptr)) { ioError = true; lastErr = GetLastError(); break; }
                    if (got == 0) {
                        eof = true;
                    } else {
                        crc = (uint32_t)mz_crc32(crc, inBuf.data(), got);
                        rawDone += got;
                        s.next_in = inBuf.data();
                        s.avail_in = got;
                    }
                }
                s.next_out = outBuf.data();
                s.avail_out = kChunk;
                int r = mz_deflate(&s, eof ? MZ_FINISH : MZ_NO_FLUSH);
                DWORD produced = kChunk - s.avail_out;
                if (produced > 0) {
                    if (!WriteFileAll(out.h, outBuf.data(), produced)) { ioError = true; lastErr = GetLastError(); break; }
                    compSize += produced;
                }
                if (r == MZ_STREAM_END) {
                    streamEnd = true;
                } else if (r != MZ_OK) {
                    ioError = true;
                    lastErr = ERROR_INVALID_DATA;
                    break;
                } else if (eof && produced == 0 && s.avail_in == 0 && s.avail_out == kChunk) {
                    ioError = true;
                    lastErr = ERROR_INVALID_DATA;
                    break;
                }
                if (!emitProgress(f.rel, false)) { canceled = true; break; }
            }
            mz_deflateEnd(&s);
            if (canceled) return cleanupFail(PackError::Canceled, L"");
            if (ioError) {
                if (lastErr == ERROR_INVALID_DATA) return cleanupFail(PackError::CompressFailed, f.rel);
                return cleanupFail(lastErr == ERROR_SUCCESS ? PackError::ReadFailed : PackError::WriteFailed, f.rel + L" (" + Win32ErrorText(lastErr) + L")");
            }
            entryFlags = kEntryDeflate;
        } else {
            crc = 0;
        }

        // Some data simply does not compress (already-packed archives, tiny files). Storing it
        // verbatim is always smaller, so rewrite the entry at the same offset in that case.
        if (fileSize > 0 && compSize >= fileSize) {
            if (!SetFilePointer64(out.h, current)) return cleanupFail(PackError::WriteFailed, f.rel);
            if (!SetFilePointer64(in.h, 0)) return cleanupFail(PackError::ReadFailed, f.rel);
            uint64_t left = fileSize;
            while (left > 0) {
                DWORD want = (DWORD)(left > kChunk ? kChunk : left);
                DWORD got = 0;
                if (!ReadFile(in.h, inBuf.data(), want, &got, nullptr) || got == 0) {
                    DWORD e = GetLastError();
                    return cleanupFail(PackError::ReadFailed, f.rel + L" (" + Win32ErrorText(e) + L")");
                }
                if (!WriteFileAll(out.h, inBuf.data(), got)) {
                    DWORD e = GetLastError();
                    return cleanupFail(PackError::WriteFailed, f.rel + L" (" + Win32ErrorText(e) + L")");
                }
                left -= got;
                if (!emitProgress(f.rel, false)) return cleanupFail(PackError::Canceled, L"");
            }
            compSize = fileSize;
            entryFlags = kEntryStored;
        }
        if (entryFlags == kEntryLzma || entryFlags == kEntryLzmaBcj) usedLzma = true;

        in.Close();
        current += compSize;
        totalComp += compSize;

        MetaEntry me{};
        me.type = kEntryFile;
        me.flags = entryFlags;
        std::string u8 = WideToUtf8(f.rel);
        if (u8.size() > 0xFFFF) return cleanupFail(PackError::Other, f.rel);
        me.name_len = (uint16_t)u8.size();
        me.attributes = f.attrs;
        me.mtime = f.mtime;
        me.offset = entryOffsetRel;
        me.comp_size = compSize;
        me.uncomp_size = fileSize;
        me.crc32 = crc;
        AppendBytes(meta, &me, sizeof(me));
        AppendBytes(meta, u8.data(), u8.size());

        ++filesDone;
        if (!emitProgress(f.rel, filesDone == (int)totalFiles)) return cleanupFail(PackError::Canceled, L"");
    }

    // 4) Metadata table
    const uint64_t metaOffsetRel = current - archiveOffset;
    if (!WriteFileAll(out.h, meta.data(), (DWORD)meta.size())) {
        DWORD e = GetLastError();
        return cleanupFail(PackError::WriteFailed, Win32ErrorText(e));
    }
    current += meta.size();
    const uint64_t archiveSize = current - archiveOffset;

    // 5) Final header
    header.magic = kArchiveMagic;
    header.version = kFormatVersion;
    header.header_size = (uint16_t)sizeof(ArchiveHeader);
    header.flags = (usedLzma ? kArchiveLzma : 0u) | (solid ? kArchiveSolid : 0u);
    header.file_count = (uint32_t)files.size();
    header.dir_count = (uint32_t)dirs.size();
    header.meta_offset = metaOffsetRel;
    header.meta_size = meta.size();
    header.data_offset = dataOffsetRel;
    header.total_uncompressed = totalRaw;
    header.total_compressed = totalComp;
    header.config_size = (uint32_t)config.size();
    header.header_crc = 0;
    header.header_crc = (uint32_t)mz_crc32(0, (const unsigned char*)&header, sizeof(header));
    header.header_crc = (uint32_t)mz_crc32(header.header_crc, config.data(), config.size());

    if (!SetFilePointer64(out.h, archiveOffset) ||
        !WriteFileAll(out.h, &header, sizeof(header))) {
        DWORD e = GetLastError();
        return cleanupFail(PackError::WriteFailed, Win32ErrorText(e));
    }

    // 6) Footer
    uint32_t archiveCrc = (uint32_t)mz_crc32(0, (const unsigned char*)&header, sizeof(header));
    archiveCrc = (uint32_t)mz_crc32(archiveCrc, config.data(), config.size());
    archiveCrc = (uint32_t)mz_crc32(archiveCrc, meta.data(), meta.size());
    Footer footer{};
    footer.magic = kFooterMagic;
    footer.version = kFormatVersion;
    footer.flags = 0;
    footer.archive_offset = archiveOffset;
    footer.archive_size = archiveSize;
    footer.archive_crc = archiveCrc;
    footer.reserved = 0;
    if (!SetFilePointer64(out.h, archiveOffset + archiveSize) ||
        !WriteFileAll(out.h, &footer, sizeof(footer))) {
        DWORD e = GetLastError();
        return cleanupFail(PackError::WriteFailed, Win32ErrorText(e));
    }
    uint64_t finalSize = archiveOffset + archiveSize + sizeof(footer);
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)finalSize;
    if (!SetFilePointerEx(out.h, li, nullptr, FILE_BEGIN) || !SetEndOfFile(out.h) || !FlushFileBuffers(out.h)) {
        DWORD e = GetLastError();
        return cleanupFail(PackError::WriteFailed, Win32ErrorText(e));
    }
    out.Close();

    // 7) Atomic replace
    if (!MoveFileExW(MakeLongPath(tempPath).c_str(), MakeLongPath(output).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DWORD e = GetLastError();
        DeleteFileW(MakeLongPath(tempPath).c_str());
        return fail(PackError::RenameFailed, output + L" (" + Win32ErrorText(e) + L")");
    }

    res.error = PackError::None;
    res.output_size = finalSize;
    res.archive_size = archiveSize;
    res.total_raw = totalRaw;
    res.total_comp = totalComp;
    res.file_count = (int)files.size();
    res.dir_count = (int)dirs.size();
    res.skipped = skipped;
    res.junk = junk;
    res.seconds = (double)(GetTickCount64() - startTick) / 1000.0;
    return res;
}

} // namespace fpk
