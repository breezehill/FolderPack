#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct { DWORD pid; HWND hwnd; } FindData;
static BOOL CALLBACK enum_proc(HWND h, LPARAM lp) {
    FindData *d = (FindData*)lp; DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == d->pid && IsWindowVisible(h)) {
        wchar_t title[256]; GetWindowTextW(h, title, 256);
        if (title[0]) { d->hwnd = h; return FALSE; }
    }
    return TRUE;
}
int wmain(int argc, wchar_t **argv) {
    if (argc < 2) return 1;
    DWORD pid = (DWORD)_wtoi(argv[1]);
    FindData d = { pid, NULL };
    EnumWindows(enum_proc, (LPARAM)&d);
    if (!d.hwnd) { wprintf(L"not found\n"); return 2; }
    ShowWindow(d.hwnd, SW_RESTORE);
    SetWindowPos(d.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetWindowPos(d.hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(d.hwnd);
    RECT r; GetWindowRect(d.hwnd, &r);
    wprintf(L"hwnd=%p rect=%ld,%ld,%ld,%ld size=%ldx%ld\n", d.hwnd, r.left, r.top, r.right, r.bottom, r.right-r.left, r.bottom-r.top);
    return 0;
}
