// Persistent builder settings and named presets.
//
// Plain "key=value" UTF-8 text under <Documents>\CeriSystemPlatform\FolderPack. Nothing here is
// binary or registry-bound on purpose: the user asked for the settings to live in their documents
// where they can see them, copy them to another machine, or edit a path by hand.
//
// Two files share one format:
//   settings.ini  - the last state of the window, written automatically so the next launch opens
//                   exactly where the previous one left off (plus the active tab and preset name)
//   presets.ini   - the named presets ("方案"), one [preset] block each

#include "preset.h"

#include <shlobj.h>
#include <cstdlib>

namespace fpk {

namespace {

// Values are paths and command lines: they can contain backslashes, and a hand-edited file could
// contain newlines. Escaping keeps the line structure unambiguous without quoting rules.
std::wstring EscapeValue(const std::wstring& v) {
    std::wstring out;
    out.reserve(v.size() + 8);
    for (wchar_t c : v) {
        if (c == L'\\') out += L"\\\\";
        else if (c == L'\n') out += L"\\n";
        else if (c == L'\r') out += L"\\r";
        else out += c;
    }
    return out;
}

std::wstring UnescapeValue(const std::wstring& v) {
    std::wstring out;
    out.reserve(v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] != L'\\' || i + 1 >= v.size()) { out += v[i]; continue; }
        const wchar_t n = v[++i];
        if (n == L'n') out += L'\n';
        else if (n == L'r') out += L'\r';
        else if (n == L'\\') out += L'\\';
        else { out += L'\\'; out += n; }
    }
    return out;
}

bool BoolOf(const std::wstring& v) {
    return v == L"1" || IEquals(v, L"true");
}

bool ReadTextFile(const std::wstring& path, std::string& out) {
    const std::wstring full = MakeLongPath(path);
    HANDLE h = CreateFileW(full.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const uint64_t size = GetFileSize64(h);
    // A settings file is a few hundred bytes; anything this large is not ours and is not worth
    // pulling into memory.
    if (size > 4ull * 1024ull * 1024ull) { CloseHandle(h); return false; }
    out.assign((size_t)size, '\0');
    DWORD got = 0;
    const bool ok = size == 0 || (ReadFile(h, &out[0], (DWORD)size, &got, nullptr) && got == (DWORD)size);
    CloseHandle(h);
    if (!ok) out.clear();
    return ok;
}

// Write to a sibling temp file and swap it in, so a crash mid-write leaves the previous file
// intact instead of a truncated one. The temp name carries the process id: two copies of the
// builder (or a second instance racing the first) writing settings at the same time would
// otherwise share one ".tmp" and one of them would swap in the other's bytes.
bool WriteTextFile(const std::wstring& path, const std::string& text) {
    const std::wstring tmp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    const std::wstring tmpLong = MakeLongPath(tmp);
    const std::wstring pathLong = MakeLongPath(path);
    HANDLE h = CreateFileW(tmpLong.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = WriteFileAll(h, text.data(), (DWORD)text.size());
    if (ok) ok = FlushFileBuffers(h) != FALSE;
    CloseHandle(h);
    if (!ok) { DeleteFileW(tmpLong.c_str()); return false; }
    if (!MoveFileExW(tmpLong.c_str(), pathLong.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmpLong.c_str());
        return false;
    }
    return true;
}

bool EnsureDir(const std::wstring& dir) {
    if (dir.empty()) return false;
    if (IsDirectory(dir)) return true;
    // SHCreateDirectoryEx builds every missing component and understands UNC paths, which a
    // hand-rolled loop over separators would get wrong for redirected folders.
    const int rc = SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return rc == ERROR_SUCCESS || rc == ERROR_ALREADY_EXISTS || rc == ERROR_FILE_EXISTS;
}

std::string WithBom(const std::wstring& text) {
    std::string data = "\xEF\xBB\xBF";  // so Notepad and other editors do not guess the code page
    data += WideToUtf8(text);
    return data;
}

void StripBom(std::string& raw) {
    if (raw.size() >= 3 && (unsigned char)raw[0] == 0xEF && (unsigned char)raw[1] == 0xBB &&
        (unsigned char)raw[2] == 0xBF) {
        raw.erase(0, 3);
    }
}

std::vector<std::wstring> SplitLines(const std::string& raw) {
    const std::wstring w = Utf8ToWide(raw);
    std::vector<std::wstring> lines;
    size_t i = 0;
    while (i <= w.size()) {
        size_t j = w.find(L'\n', i);
        if (j == std::wstring::npos) j = w.size();
        std::wstring line = w.substr(i, j - i);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        lines.push_back(line);
        if (j == w.size()) break;
        i = j + 1;
    }
    return lines;
}

// Applies one "key=value" pair to the settings block. Returns false for keys that belong to the
// caller (tab, scheme, preset name) or are unknown - unknown keys are ignored so a newer build's
// file still opens in an older one.
bool ApplySettingKey(BuilderSettings& s, const std::wstring& key, const std::wstring& val) {
    if (key == L"source") s.source_dir = val;
    else if (key == L"output") s.output_file = val;
    else if (key == L"output_auto") s.output_auto = BoolOf(val);
    else if (key == L"target") s.target_dir = val;
    else if (key == L"target_auto") s.target_auto = BoolOf(val);
    else if (key == L"target_base") s.target_base = val;
    else if (key == L"run_checked") s.run_checked = BoolOf(val);
    else if (key == L"run") s.run_path = val;
    else if (key == L"run_args") s.run_args = val;
    else if (key == L"run_auto") s.run_auto = BoolOf(val);
    else if (key == L"run64") s.run_path_x64 = val;
    else if (key == L"arch") {
        const int n = _wtoi(val.c_str());
        s.arch = n < 0 ? 0 : (n > 2 ? 2 : n);
    }
    else if (key == L"icon") s.icon_file = val;
    else if (key == L"version") s.version_source = val;
    else if (key == L"name_en") s.package_name_en = val;
    else if (key == L"level") {
        const int n = _wtoi(val.c_str());
        s.level = n < 0 ? 0 : (n > 2 ? 2 : n);
    }
    else if (key == L"opt_admin") s.request_admin = BoolOf(val);
    else if (key == L"opt_silent") s.silent = BoolOf(val);
    else if (key == L"opt_overwrite") s.overwrite = BoolOf(val);
    else if (key == L"opt_delete") s.delete_after_run = BoolOf(val);
    else if (key == L"opt_desktop") s.desktop_shortcut = BoolOf(val);
    else if (key == L"opt_startmenu") s.start_menu_shortcut = BoolOf(val);
    else if (key == L"opt_hide_dir") s.hide_dir = BoolOf(val);
    else if (key == L"opt_hide_files") s.hide_files = BoolOf(val);
    else return false;
    return true;
}

} // namespace

std::wstring SettingsDir() {
    wchar_t docs[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL | CSIDL_FLAG_CREATE, nullptr, SHGFP_TYPE_CURRENT, docs)) &&
        docs[0]) {
        return JoinPath(JoinPath(std::wstring(docs), L"CeriSystemPlatform"), L"FolderPack");
    }
    // A profile without a shell folder is rare, but %USERPROFILE% is the next best guess and
    // better than losing the settings silently.
    const std::wstring profile = ExpandEnvironment(L"%USERPROFILE%");
    if (!profile.empty() && profile[0] != L'%')
        return JoinPath(JoinPath(JoinPath(profile, L"Documents"), L"CeriSystemPlatform"), L"FolderPack");
    return std::wstring();
}

std::wstring LastStateFile() {
    const std::wstring dir = SettingsDir();
    return dir.empty() ? std::wstring() : JoinPath(dir, L"settings.ini");
}

std::wstring PresetsFile() {
    const std::wstring dir = SettingsDir();
    return dir.empty() ? std::wstring() : JoinPath(dir, L"presets.ini");
}

std::wstring SerializeSettings(const BuilderSettings& s) {
    std::wstring out;
    auto add = [&](const wchar_t* key, const std::wstring& v) {
        out += key;
        out += L'=';
        out += EscapeValue(v);
        out += L'\n';
    };
    auto addb = [&](const wchar_t* key, bool b) {
        out += key;
        out += b ? L"=1\n" : L"=0\n";
    };
    add(L"source", s.source_dir);
    add(L"output", s.output_file);
    addb(L"output_auto", s.output_auto);
    add(L"target", s.target_dir);
    addb(L"target_auto", s.target_auto);
    add(L"target_base", s.target_base);
    addb(L"run_checked", s.run_checked);
    add(L"run", s.run_path);
    add(L"run_args", s.run_args);
    addb(L"run_auto", s.run_auto);
    add(L"run64", s.run_path_x64);
    const int arch = s.arch < 0 ? 0 : (s.arch > 2 ? 2 : s.arch);
    add(L"arch", FormatInt((uint64_t)arch));
    add(L"icon", s.icon_file);
    add(L"version", s.version_source);
    add(L"name_en", s.package_name_en);
    const int level = s.level < 0 ? 0 : (s.level > 2 ? 2 : s.level);
    add(L"level", FormatInt((uint64_t)level));
    addb(L"opt_admin", s.request_admin);
    addb(L"opt_silent", s.silent);
    addb(L"opt_overwrite", s.overwrite);
    addb(L"opt_delete", s.delete_after_run);
    addb(L"opt_desktop", s.desktop_shortcut);
    addb(L"opt_startmenu", s.start_menu_shortcut);
    addb(L"opt_hide_dir", s.hide_dir);
    addb(L"opt_hide_files", s.hide_files);
    return out;
}

bool LoadLastState(BuilderSettings& out) {
    std::string raw;
    const std::wstring path = LastStateFile();
    if (path.empty() || !ReadTextFile(path, raw)) return false;
    StripBom(raw);

    out = BuilderSettings();
    bool any = false;
    for (const std::wstring& line : SplitLines(raw)) {
        if (line.empty() || line[0] == L'#') continue;
        const size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        const std::wstring key = Trim(line.substr(0, eq));
        const std::wstring val = UnescapeValue(line.substr(eq + 1));
        if (key == L"tab") {
            const int n = _wtoi(val.c_str());
            out.active_tab = n < 0 ? 0 : (n > kBuilderLastTab ? kBuilderLastTab : n);
        } else if (key == L"scheme") {
            out.active_scheme = val;
        } else if (ApplySettingKey(out, key, val)) {
            any = true;
        }
    }
    return any;
}

bool SaveLastState(const BuilderSettings& s) {
    const std::wstring dir = SettingsDir();
    const std::wstring path = LastStateFile();
    if (dir.empty() || path.empty() || !EnsureDir(dir)) return false;
    std::wstring text;
    text += L"# FolderPack settings v1 - written automatically; safe to delete\n";
    text += SerializeSettings(s);
    text += L"tab=" + FormatInt((uint64_t)(s.active_tab < 0 ? 0
                                                 : (s.active_tab > kBuilderLastTab ? kBuilderLastTab
                                                                                   : s.active_tab))) + L"\n";
    text += L"scheme=" + EscapeValue(s.active_scheme) + L"\n";
    return WriteTextFile(path, WithBom(text));
}

std::vector<Preset> LoadPresets() {
    std::vector<Preset> list;
    std::string raw;
    const std::wstring path = PresetsFile();
    if (path.empty() || !ReadTextFile(path, raw)) return list;
    StripBom(raw);

    Preset cur;
    bool in = false;
    auto flush = [&]() {
        if (in && !Trim(cur.name).empty()) list.push_back(cur);
        cur = Preset();
    };
    for (const std::wstring& line : SplitLines(raw)) {
        if (line == L"[preset]") {
            flush();
            in = true;
            continue;
        }
        if (!in || line.empty() || line[0] == L'#') continue;
        const size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        const std::wstring key = Trim(line.substr(0, eq));
        const std::wstring val = UnescapeValue(line.substr(eq + 1));
        if (key == L"name") cur.name = val;
        else if (key == L"saved") cur.saved_at = val;
        else ApplySettingKey(cur.settings, key, val);
    }
    flush();
    return list;
}

bool SavePresets(const std::vector<Preset>& presets) {
    const std::wstring dir = SettingsDir();
    const std::wstring path = PresetsFile();
    if (dir.empty() || path.empty() || !EnsureDir(dir)) return false;
    std::wstring text = L"# FolderPack presets v1 - one [preset] block per saved preset\n";
    for (const Preset& p : presets) {
        text += L"\n[preset]\n";
        text += L"name=" + EscapeValue(p.name) + L"\n";
        text += L"saved=" + EscapeValue(p.saved_at) + L"\n";
        text += SerializeSettings(p.settings);
    }
    return WriteTextFile(path, WithBom(text));
}

} // namespace fpk
