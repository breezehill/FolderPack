#include "common.h"
#include <shellapi.h>
#include <algorithm>
#include <cstdio>
#include <cstdarg>
#include <cwctype>

namespace fpk {

std::wstring Utf8ToWide(const std::string& s, bool* ok) {
    if (ok) *ok = true;
    if (s.empty()) return std::wstring();
    // Strict UTF-8 first: archives carry their strings as UTF-8, and a byte sequence that is not
    // valid UTF-8 there means the package is damaged, which the callers that pass `ok` act on.
    // Hand-edited files are the other case - Notepad still offers "ANSI" on save - so a failure is
    // expected often enough to be worth recovering from rather than dropping: the same bytes are
    // reinterpreted as the ANSI code page. The code page has to be fixed here and reused for the
    // sizing call and the write, because the two passes must agree on the character count; counting
    // leniently and then writing strictly leaves the buffer as a run of NULs, and every setting in
    // the file silently disappears.
    UINT cp = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    int n = MultiByteToWideChar(cp, flags, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) {
        if (ok) *ok = false;
        cp = CP_ACP;
        flags = 0;  // MB_ERR_INVALID_CHARS is not allowed for an ANSI code page
        n = MultiByteToWideChar(cp, flags, s.data(), (int)s.size(), nullptr, 0);
        if (n <= 0) return std::wstring();
    }
    std::wstring out((size_t)n, L'\0');
    const int got = MultiByteToWideChar(cp, flags, s.data(), (int)s.size(), &out[0], n);
    if (got <= 0) {
        if (ok) *ok = false;
        return std::wstring();
    }
    if (got < n) out.resize((size_t)got);
    return out;
}

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}

std::wstring ToLower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

std::wstring Trim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) ++a;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) --b;
    return s.substr(a, b - a);
}

// The builder saves its output as "<folder>_单文件.exe" (Chinese UI) or "<folder>_Setup.exe"
// (English UI), and the stub takes that file stem as the package's own name. The suffix describes
// how the file was made, not what the program is, so every place that *shows* the name to a person
// drops it. The archive keeps the original stem untouched: the default extraction folder is named
// after the EXE, and renaming it would move the user's files for a cosmetic reason.
std::wstring StripPackagingSuffix(const std::wstring& name) {
    static const wchar_t* const kSuffixes[] = {
        L"_单文件", L"单文件", L"_setup", L"-setup", L" setup", L"_single", L"-single", L" single",
    };
    std::wstring s = Trim(name);
    bool stripped = false;
    // Repeated, because a package is often built from a previous package's output:
    // "Acme_单文件_Setup.exe" carries two suffixes, and one pass would leave "_单文件" behind.
    for (bool again = true; again;) {
        again = false;
        for (const wchar_t* suf : kSuffixes) {
            const size_t n = wcslen(suf);
            if (s.size() <= n) continue;   // never let the name collapse to nothing
            if (ToLower(s.substr(s.size() - n)) != suf) continue;
            s = Trim(s.substr(0, s.size() - n));
            again = stripped = true;
            break;
        }
    }
    // Only touch dangling separators when something was actually removed, so a name that
    // legitimately ends with '_' keeps it. A package literally called "_单文件" has nothing left to
    // show once the suffix goes, so it keeps its original name instead of becoming "_".
    if (stripped) {
        while (!s.empty() && (s.back() == L'_' || s.back() == L'-' || s.back() == L' ')) s.pop_back();
        if (s.empty()) return Trim(name);
    }
    return s;
}

bool IEquals(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), TRUE) == CSTR_EQUAL;
}

bool StartsWithI(const std::wstring& s, const std::wstring& prefix) {
    if (s.size() < prefix.size()) return false;
    return CompareStringOrdinal(s.c_str(), (int)prefix.size(), prefix.c_str(), (int)prefix.size(), TRUE) == CSTR_EQUAL;
}

bool IsSystemJunkFile(const std::wstring& name) {
    // Exact names first: these are the ones that are almost always Explorer's doing and never part of
    // a piece of software.
    static const wchar_t* const kNames[] = {
        L"thumbs.db", L"ehthumbs.db", L"ehthumbs_vista.db", L"thumbs.db:encryptable",
        L"desktop.ini", L".ds_store", L".localized", L".fuse_hidden", L"icon\r",
    };
    for (const wchar_t* n : kNames) {
        if (IEquals(name, n)) return true;
    }
    // Prefixes: "~$" is how Office marks a file it has open, "._" is the macOS resource fork that
    // ends up in a folder after it has been shared with a Mac.
    return StartsWithI(name, L"~$") || StartsWithI(name, L"._");
}

std::wstring FormatInt(uint64_t v) {
    wchar_t buf[64];
    swprintf(buf, 64, L"%llu", (unsigned long long)v);
    return buf;
}

std::wstring FormatStr(const wchar_t* fmt, ...) {
    wchar_t buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnwprintf(buf, 1023, fmt, ap);
    va_end(ap);
    if (n < 0) { buf[1023] = L'\0'; return buf; }
    if (n > 1023) n = 1023;
    buf[n] = L'\0';
    return buf;
}

std::wstring FormatBytes(uint64_t bytes) {
    wchar_t buf[64];
    if (bytes < 1024ULL) {
        swprintf(buf, 64, L"%llu B", (unsigned long long)bytes);
    } else if (bytes < 1024ULL * 1024ULL) {
        swprintf(buf, 64, L"%.1f KB", (double)bytes / 1024.0);
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
        swprintf(buf, 64, L"%.1f MB", (double)bytes / (1024.0 * 1024.0));
    } else {
        swprintf(buf, 64, L"%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    }
    return buf;
}

std::wstring FormatDuration(double seconds) {
    wchar_t buf[64];
    if (seconds < 60.0) swprintf(buf, 64, L"%.1f s", seconds);
    else swprintf(buf, 64, L"%d:%04.1f", (int)(seconds / 60.0), seconds - (int)(seconds / 60.0) * 60.0);
    return buf;
}

std::wstring GetExePath() {
    std::wstring buf(1024, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(nullptr, &buf[0], (DWORD)buf.size());
        if (n == 0) return std::wstring();
        if (n < buf.size() - 1) { buf.resize(n); return buf; }
        buf.resize(buf.size() * 2);
    }
}

std::wstring GetExeDirectory() {
    return DirName(GetExePath());
}

std::wstring JoinPath(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    wchar_t last = a.back();
    if (last == L'\\' || last == L'/') return a + b;
    return a + L"\\" + b;
}

std::wstring BaseName(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

std::wstring DirName(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return std::wstring();
    if (pos == 2 && path.size() > 2 && path[1] == L':') return path.substr(0, 3);
    if (pos == 0) return path.substr(0, 1);
    return path.substr(0, pos);
}

std::wstring FileStem(const std::wstring& path) {
    std::wstring base = BaseName(path);
    size_t pos = base.find_last_of(L'.');
    if (pos == std::wstring::npos || pos == 0) return base;
    return base.substr(0, pos);
}

std::wstring NormalizePath(const std::wstring& path) {
    if (path.empty()) return std::wstring();
    DWORD n = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (n == 0) return path;
    std::wstring buf(n, L'\0');
    DWORD m = GetFullPathNameW(path.c_str(), n, &buf[0], nullptr);
    if (m == 0) return path;
    buf.resize(m);
    // Strip trailing slashes, but keep drive roots like "C:\".
    while (buf.size() > 3 && (buf.back() == L'\\' || buf.back() == L'/')) buf.pop_back();
    if (buf.size() == 3 && buf[1] == L':' && (buf[2] == L'\\' || buf[2] == L'/')) buf[2] = L'\\';
    for (auto& c : buf) if (c == L'/') c = L'\\';
    return buf;
}

std::wstring MakeLongPath(const std::wstring& path) {
    if (path.size() < 240 || path.rfind(L"\\\\?\\", 0) == 0) return path;
    if (path.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + path.substr(2);
    return L"\\\\?\\" + path;
}

bool IsPathInside(const std::wstring& child, const std::wstring& parent) {
    std::wstring c = ToLower(NormalizePath(child));
    std::wstring p = ToLower(NormalizePath(parent));
    if (c.empty() || p.empty()) return false;
    if (c == p) return true;
    if (p.back() != L'\\') p.push_back(L'\\');
    return c.size() > p.size() && c.compare(0, p.size(), p) == 0;
}

bool PathExists(const std::wstring& path) {
    return GetFileAttributesW(MakeLongPath(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool IsDirectory(const std::wstring& path) {
    DWORD a = GetFileAttributesW(MakeLongPath(path).c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring ExpandEnvironment(const std::wstring& s) {
    if (s.empty()) return s;
    DWORD n = ExpandEnvironmentStringsW(s.c_str(), nullptr, 0);
    if (n == 0) return s;
    std::wstring out(n, L'\0');
    DWORD m = ExpandEnvironmentStringsW(s.c_str(), &out[0], n);
    if (m == 0 || m > n) return s;
    out.resize(m - 1);
    return out;
}

std::wstring Win32ErrorText(DWORD err) {
    wchar_t* msg = nullptr;
    DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, err, 0, (LPWSTR)&msg, 0, nullptr);
    std::wstring out;
    if (n && msg) {
        out.assign(msg, n);
        while (!out.empty() && (out.back() == L'\r' || out.back() == L'\n' || out.back() == L' ' || out.back() == L'.')) out.pop_back();
    }
    if (msg) LocalFree(msg);
    if (out.empty()) {
        wchar_t buf[64];
        swprintf(buf, 64, L"error %lu", (unsigned long)err);
        out = buf;
    }
    return out;
}

std::wstring EnsureExtension(const std::wstring& path, const std::wstring& ext) {
    std::wstring base = BaseName(path);
    if (base.size() >= ext.size() && IEquals(base.substr(base.size() - ext.size()), ext)) return path;
    return path + ext;
}

UiLang DetectSystemLanguage() {
    LANGID lang = GetUserDefaultUILanguage();
    if (PRIMARYLANGID(lang) == LANG_CHINESE) return UiLang::Zh;
    return UiLang::En;
}

bool ParseLangOverride(const std::wstring& arg, UiLang& out) {
    std::wstring a = ToLower(Trim(arg));
    // Accept: /lang=en, -lang=zh, --lang en, /en, /zh
    std::wstring val;
    if (a == L"/en" || a == L"-en" || a == L"--en" || a == L"/english" || a == L"--english") { out = UiLang::En; return true; }
    if (a == L"/zh" || a == L"-zh" || a == L"--zh" || a == L"/cn" || a == L"--cn" || a == L"/chinese" || a == L"--chinese") { out = UiLang::Zh; return true; }
    if (a.rfind(L"/lang=", 0) == 0) val = a.substr(6);
    else if (a.rfind(L"-lang=", 0) == 0) val = a.substr(6);
    else if (a.rfind(L"--lang=", 0) == 0) val = a.substr(7);
    if (!val.empty()) {
        if (val.rfind(L"en", 0) == 0) { out = UiLang::En; return true; }
        if (val.rfind(L"zh", 0) == 0 || val == L"cn") { out = UiLang::Zh; return true; }
    }
    return false;
}

UiLang ResolveLanguage(const std::wstring& commandLine) {
    UiLang lang = DetectSystemLanguage();
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(commandLine.empty() ? GetCommandLineW() : commandLine.c_str(), &argc);
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            if (ParseLangOverride(argv[i], lang)) break;
            // Support two-token form: --lang en
            std::wstring a = ToLower(argv[i]);
            if ((a == L"--lang" || a == L"-lang" || a == L"/lang") && i + 1 < argc) {
                ParseLangOverride(L"/lang=" + std::wstring(argv[i + 1]), lang);
                break;
            }
        }
        LocalFree(argv);
    }
    return lang;
}

bool ReadFileAt(HANDLE h, uint64_t offset, void* buf, DWORD bytes) {
    if (!SetFilePointer64(h, offset)) return false;
    BYTE* p = (BYTE*)buf;
    DWORD left = bytes;
    while (left > 0) {
        DWORD got = 0;
        if (!ReadFile(h, p, left, &got, nullptr) || got == 0) return false;
        p += got;
        left -= got;
    }
    return true;
}

bool WriteFileAll(HANDLE h, const void* buf, DWORD bytes, DWORD* writtenOut) {
    const BYTE* p = (const BYTE*)buf;
    DWORD left = bytes;
    while (left > 0) {
        DWORD put = 0;
        if (!WriteFile(h, p, left, &put, nullptr) || put == 0) return false;
        p += put;
        left -= put;
    }
    if (writtenOut) *writtenOut = bytes;
    return true;
}

uint64_t GetFileSize64(HANDLE h) {
    LARGE_INTEGER li;
    if (!GetFileSizeEx(h, &li)) return 0;
    return (uint64_t)li.QuadPart;
}

bool SetFilePointer64(HANDLE h, uint64_t offset) {
    LARGE_INTEGER li;
    li.QuadPart = (LONGLONG)offset;
    return SetFilePointerEx(h, li, nullptr, FILE_BEGIN) != 0;
}

} // namespace fpk
