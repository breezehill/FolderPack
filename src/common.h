#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <string>
#include <vector>
#include <cstdint>

namespace fpk {

enum class UiLang { Zh, En };

// ---- text / encoding ----
std::wstring Utf8ToWide(const std::string& s, bool* ok = nullptr);
std::string WideToUtf8(const std::wstring& s);
std::wstring ToLower(std::wstring s);
std::wstring Trim(const std::wstring& s);
// Drops the packaging suffix the builder appends to its output ("_单文件" / "_Setup") so a name
// can be shown to a person without the reminder of how the file was produced.
std::wstring StripPackagingSuffix(const std::wstring& name);
bool IEquals(const std::wstring& a, const std::wstring& b);
// True for the files Windows, macOS and Office leave behind to describe a folder rather than to be
// part of its contents: thumbnail caches, per-folder settings, AppleDouble stubs and Office lock
// files. They belong to the machine that made them, they are frequently locked by Explorer, and a
// package that tries to write one into Program Files can fail for reasons the user cannot fix.
bool IsSystemJunkFile(const std::wstring& name);
bool StartsWithI(const std::wstring& s, const std::wstring& prefix);
std::wstring FormatBytes(uint64_t bytes);
std::wstring FormatDuration(double seconds);
std::wstring FormatInt(uint64_t v);
std::wstring FormatStr(const wchar_t* fmt, ...);

// ---- paths ----
std::wstring GetExePath();
std::wstring GetExeDirectory();
std::wstring JoinPath(const std::wstring& a, const std::wstring& b);
std::wstring BaseName(const std::wstring& path);
std::wstring DirName(const std::wstring& path);
std::wstring FileStem(const std::wstring& path);
std::wstring NormalizePath(const std::wstring& path);
std::wstring MakeLongPath(const std::wstring& path);
bool IsPathInside(const std::wstring& child, const std::wstring& parent);
bool PathExists(const std::wstring& path);
bool IsDirectory(const std::wstring& path);
std::wstring ExpandEnvironment(const std::wstring& s);
std::wstring Win32ErrorText(DWORD err);
std::wstring EnsureExtension(const std::wstring& path, const std::wstring& ext);

// ---- language ----
UiLang DetectSystemLanguage();
bool ParseLangOverride(const std::wstring& arg, UiLang& out);
UiLang ResolveLanguage(const std::wstring& commandLine);

// ---- file helpers ----
bool ReadFileAt(HANDLE h, uint64_t offset, void* buf, DWORD bytes);
bool WriteFileAll(HANDLE h, const void* buf, DWORD bytes, DWORD* writtenOut = nullptr);
uint64_t GetFileSize64(HANDLE h);
bool SetFilePointer64(HANDLE h, uint64_t offset);

inline const wchar_t* LangText(UiLang lang, const wchar_t* zh, const wchar_t* en) {
    return lang == UiLang::Zh ? zh : en;
}

} // namespace fpk
