// Tiny UI automation helper for testing the custom-drawn FolderPack windows.
// Usage:
//   uia <class> click <logicalW> <x> <y>
//   uia <class> focus <ctrlId>
//   uia <class> key <vk>
//   uia <class> focused
//   uia <class> settext <logicalW> <ctrlId> <text>
//   uia <class> gettext <logicalW> <ctrlId>
//   uia <class> drop <logicalW> <folder>
//   uia <class> info <logicalW>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <cstdio>
#include <string>

static HWND FindByClass(const wchar_t* cls) {
    struct Ctx { const wchar_t* cls; HWND found; } ctx{ cls, nullptr };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        Ctx* c = (Ctx*)lp;
        wchar_t buf[128];
        GetClassNameW(h, buf, 128);
        if (IsWindowVisible(h) && wcscmp(buf, c->cls) == 0) { c->found = h; return FALSE; }
        return TRUE;
    }, (LPARAM)&ctx);
    return ctx.found;
}

// Find a message box (#32770) that belongs to a given process, so tests never answer somebody
// else's dialog that happens to share the class name.
static HWND FindDialogOfPid(DWORD pid) {
    struct Ctx { DWORD pid; HWND found; } ctx{ pid, nullptr };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        Ctx* c = (Ctx*)lp;
        DWORD owner = 0;
        GetWindowThreadProcessId(h, &owner);
        if (owner != c->pid) return TRUE;
        wchar_t buf[64];
        GetClassNameW(h, buf, 64);
        if (wcscmp(buf, L"#32770") != 0) return TRUE;
        c->found = h;
        return FALSE;
    }, (LPARAM)&ctx);
    return ctx.found;
}

// Terminates every process that owns a visible window of the given class. Test runs leave the
// package sitting on its "Close / Retry" buttons, and a leftover instance would otherwise swallow
// the next test's click, so each test starts from a clean slate.
static int KillAllOfClass(const wchar_t* cls) {
    struct Ctx { const wchar_t* cls; int killed; } ctx{ cls, 0 };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        Ctx* c = (Ctx*)lp;
        wchar_t buf[128];
        GetClassNameW(h, buf, 128);
        if (!IsWindowVisible(h) || wcscmp(buf, c->cls) != 0) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid) {
            HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
            if (p) {
                TerminateProcess(p, 0);
                CloseHandle(p);
                c->killed++;
            }
        }
        return TRUE;
    }, (LPARAM)&ctx);
    printf("%d\n", ctx.killed);
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    // "pidof" only needs <class> <cmd>; everything else takes at least one more argument.
    if (argc < 3) return 2;
    std::wstring cls = argv[1], cmd = argv[2];
    if (cmd == L"killall") return KillAllOfClass(cls.c_str());
    if (cmd == L"dlgpid") {
        if (argc < 4) return 2;
        // uia <pid> dlgpid <buttonId>
        HWND dlg = FindDialogOfPid((DWORD)_wtoi(argv[1]));
        if (!dlg) { fwprintf(stderr, L"dialog not found\n"); return 3; }
        PostMessageW(dlg, WM_COMMAND, MAKEWPARAM(_wtoi(argv[3]), BN_CLICKED), 0);
        return 0;
    }
    HWND hwnd = FindByClass(cls.c_str());
    if (!hwnd) { fwprintf(stderr, L"window not found\n"); return 3; }
    if (cmd == L"pidof") {
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        printf("%lu\n", (unsigned long)pid);
        return 0;
    }
    if (cmd == L"close") {
        // A cancelled run stays open on its "Close / Retry" buttons, so a leftover window from a
        // previous test would otherwise be picked up by FindByClass and receive the next click.
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
        return 0;
    }
    if (cmd == L"click") {
        int lw = _wtoi(argv[3]);
        int x = _wtoi(argv[4]), y = _wtoi(argv[5]);
        RECT rc; GetClientRect(hwnd, &rc);
        double s = (double)(rc.right - rc.left) / lw;
        int px = (int)(x * s + 0.5), py = (int)(y * s + 0.5);
        LPARAM lp = MAKELPARAM(px, py);
        PostMessageW(hwnd, WM_MOUSEMOVE, 0, lp);
        PostMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, lp);
        PostMessageW(hwnd, WM_LBUTTONUP, 0, lp);
        return 0;
    }
    if (cmd == L"key") {
        if (argc < 4) return 2;
        // Posts rather than synthesises input, so a test can exercise a handler without stealing
        // the real keyboard from whoever is at the machine.
        PostMessageW(hwnd, WM_KEYDOWN, (WPARAM)_wtoi(argv[3]), 1);
        return 0;
    }
    if (cmd == L"focused") {
        // Reports which window of the target process holds the focus as "<class>#<ctrlId>": the
        // difference between "the panel took focus" and "focus fell on a hidden field" is exactly
        // what a keyboard test needs to know.
        DWORD owner = GetWindowThreadProcessId(hwnd, nullptr);
        DWORD self = GetCurrentThreadId();
        if (owner != self) AttachThreadInput(self, owner, TRUE);
        HWND f = GetFocus();
        if (owner != self) AttachThreadInput(self, owner, FALSE);
        if (!f) { printf("none\n"); return 0; }
        wchar_t cls[128] = {};
        GetClassNameW(f, cls, 128);
        printf("%ls#%d\n", cls, GetDlgCtrlID(f));
        return 0;
    }
    if (cmd == L"focus") {
        HWND e = GetDlgItem(hwnd, _wtoi(argv[3]));
        if (!e) return 4;
        // Posting a click only reaches the parent, and SetFocus refuses to cross threads, so attach
        // to the owning input queue for the duration of the call. Prints 1 when the field really
        // holds the focus afterwards, which is what the focus-ring test asserts on.
        DWORD owner = GetWindowThreadProcessId(hwnd, nullptr);
        DWORD self = GetCurrentThreadId();
        if (owner != self) AttachThreadInput(self, owner, TRUE);
        SetFocus(e);
        BOOL ok = GetFocus() == e;
        if (owner != self) AttachThreadInput(self, owner, FALSE);
        printf("%d\n", ok ? 1 : 0);
        return ok ? 0 : 7;
    }
    if (cmd == L"settext") {
        HWND e = GetDlgItem(hwnd, _wtoi(argv[4]));
        if (!e) return 4;
        SendMessageW(e, WM_SETTEXT, 0, (LPARAM)argv[5]);
        return 0;
    }
    if (cmd == L"gettext") {
        HWND e = GetDlgItem(hwnd, _wtoi(argv[4]));
        if (!e) return 4;
        wchar_t buf[4096] = L"";
        SendMessageW(e, WM_GETTEXT, 4095, (LPARAM)buf);
        int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
        std::string s(n > 0 ? n - 1 : 0, '\0');
        if (n > 1) WideCharToMultiByte(CP_UTF8, 0, buf, -1, &s[0], n, nullptr, nullptr);
        fwrite(s.data(), 1, s.size(), stdout);
        fputc('\n', stdout);
        return 0;
    }
    if (cmd == L"drop") {
        const wchar_t* path = argv[4];
        SIZE_T chars = wcslen(path) + 2;
        SIZE_T bytes = sizeof(DROPFILES) + chars * sizeof(wchar_t);
        HGLOBAL hg = GlobalAlloc(GHND, bytes);
        if (!hg) return 5;
        DROPFILES* df = (DROPFILES*)GlobalLock(hg);
        df->pFiles = sizeof(DROPFILES);
        df->fWide = TRUE;
        wchar_t* dst = (wchar_t*)((BYTE*)df + sizeof(DROPFILES));
        memcpy(dst, path, wcslen(path) * sizeof(wchar_t));
        dst[wcslen(path)] = L'\0';
        dst[wcslen(path) + 1] = L'\0';
        GlobalUnlock(hg);
        PostMessageW(hwnd, WM_DROPFILES, (WPARAM)hg, 0);
        return 0;
    }
    if (cmd == L"dlgbtn") {
        int id = _wtoi(argv[3]);
        PostMessageW(hwnd, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), 0);
        return 0;
    }
    if (cmd == L"info") {
        RECT rc; GetClientRect(hwnd, &rc);
        printf("hwnd=%p client=%ldx%ld\n", (void*)hwnd, rc.right - rc.left, rc.bottom - rc.top);
        return 0;
    }
    return 6;
}
