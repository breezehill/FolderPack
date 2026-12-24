// Pins the code-page behaviour of the settings reader - the R-1 finding from the release review.
//
// settings.ini is written as UTF-8 with a BOM, but the README and the About card both tell the user
// where it lives, and an editor that does not understand the BOM saves it back in the ANSI code
// page. On a Chinese system that is GBK, and GBK bytes are not valid UTF-8. Before the fix the
// reader sized the buffer with the strict converter and filled it with the lenient one, so every
// byte decoded to U+FFFD - or, when the caller passed no status pointer, to a run of NULs, which
// dropped every setting in the file without a word.
//
// The probe works on the text rather than on the file on disk: LoadLastState() reads from the
// user's Documents folder, and a test that rewrote somebody's real settings to prove a point would
// be worse than the bug. Everything between the file and the settings struct is exercised here.
//
//   1. a settings block written as UTF-8 decodes back to the text that was written,
//   2. the same block written as ANSI decodes back to that same text,
//   3. the ANSI bytes are still reported as "not UTF-8" when a status is requested, because that
//      status is what keeps a damaged package from being read as a valid one.
#include "common.h"
#include "preset.h"

#include <cstdio>
#include <string>

using namespace fpk;

static int fails = 0;

static void Check(bool ok, const wchar_t* what) {
    // %ls for both: in this runtime %s in a wide format string means a narrow argument, and a wide
    // literal passed to it prints as its first byte and a NUL.
    wprintf(L"  %ls %ls\n", ok ? L"ok  " : L"FAIL", what);
    if (!ok) ++fails;
}

// What an editor does when it saves the file "as ANSI": the system code page, no BOM.
static std::string WideToAnsi(const std::wstring& s) {
    const int n = WideCharToMultiByte(CP_ACP, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_ACP, 0, s.data(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}

// Whether the system code page can hold this text at all. On a Western system "资料" has no ANSI
// form and becomes "??", which would make the round trip fail for a reason that has nothing to do
// with the bug - so that machine skips the ANSI half and says so.
static bool AnsiCanRepresent(const std::wstring& s) {
    const std::string acp = WideToAnsi(s);
    if (acp.empty()) return false;
    const int n = MultiByteToWideChar(CP_ACP, 0, acp.data(), (int)acp.size(), nullptr, 0);
    if (n <= 0) return false;
    std::wstring back((size_t)n, L'\0');
    MultiByteToWideChar(CP_ACP, 0, acp.data(), (int)acp.size(), &back[0], n);
    return back == s;
}

int wmain() {
    // Non-ASCII on purpose: paths the user typed in Chinese are the whole point.
    BuilderSettings s;
    s.source_dir = L"C:\\资料\\安装包";
    s.output_file = L"D:\\备份\\智运维_单文件.exe";
    s.target_dir = L"%ProgramFiles(x86)%\\星火智运维\\app";
    s.package_name_en = L"SmartOps Setup";
    s.level = 2;
    s.silent = true;
    const std::wstring text = SerializeSettings(s);

    bool ok = false;
    const std::wstring utf8 = Utf8ToWide(WideToUtf8(text), &ok);
    Check(ok && utf8 == text, L"UTF-8 block decodes to the text that was written");

    const UINT acp = GetACP();
    if (acp == CP_UTF8) {
        // The machine is set to use UTF-8 everywhere, so there is no ANSI code page to fall back
        // to and no bug to catch. Saying so beats a green tick that proves nothing.
        wprintf(L"  skip ANSI half: this system's code page is UTF-8\n");
    } else if (!AnsiCanRepresent(text)) {
        wprintf(L"  skip ANSI half: code page %u cannot represent the test paths\n", acp);
    } else {
        const std::string ansi = WideToAnsi(text);
        const std::wstring back = Utf8ToWide(ansi);
        Check(back == text, L"ANSI block decodes to the text that was written");
        Check(back.find(L'\0') == std::wstring::npos, L"no NUL padding in the decoded text");
        // A NUL run of the right length still compares unequal above, but only because the text is
        // shorter than the buffer; the padding check is what makes the failure legible.

        bool okAnsi = true;
        Utf8ToWide(ansi, &okAnsi);
        Check(!okAnsi, L"ANSI bytes are reported as not UTF-8 when a status is requested");
    }

    if (fails == 0) {
        wprintf(L"settings probe passed\n");
        return 0;
    }
    wprintf(L"settings probe failed: %d check(s)\n", fails);
    return 1;
}
