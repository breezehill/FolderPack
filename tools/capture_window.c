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
    if (argc < 3) return 1;
    DWORD pid = (DWORD)_wtoi(argv[1]);
    FindData d = { pid, NULL };
    EnumWindows(enum_proc, (LPARAM)&d);
    if (!d.hwnd) { wprintf(L"not found\n"); return 2; }
    RECT r; GetWindowRect(d.hwnd, &r);
    int w = r.right - r.left, h = r.bottom - r.top;
    HDC sdc = GetDC(NULL);
    HDC mdc = CreateCompatibleDC(sdc);
    HBITMAP bmp = CreateCompatibleBitmap(sdc, w, h);
    SelectObject(mdc, bmp);
    BOOL ok = PrintWindow(d.hwnd, mdc, 2);
    if (!ok) ok = PrintWindow(d.hwnd, mdc, 0);
    wprintf(L"hwnd=%p rect=%ld,%ld size=%dx%d print=%d\n", d.hwnd, r.left, r.top, w, h, ok);
    BITMAPINFO bi; ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 24; bi.bmiHeader.biCompression = BI_RGB;
    int stride = ((w * 3 + 3) & ~3);
    unsigned char *bits = (unsigned char*)malloc(stride * h);
    GetDIBits(mdc, bmp, 0, h, bits, &bi, DIB_RGB_COLORS);
    BITMAPFILEHEADER bf; ZeroMemory(&bf, sizeof(bf));
    bf.bfType = 0x4D42; bf.bfOffBits = sizeof(bf) + sizeof(BITMAPINFOHEADER);
    bf.bfSize = bf.bfOffBits + stride * h;
    FILE *f = _wfopen(argv[2], L"wb");
    if (!f) return 3;
    fwrite(&bf, sizeof(bf), 1, f);
    fwrite(&bi.bmiHeader, sizeof(BITMAPINFOHEADER), 1, f);
    fwrite(bits, stride, h, f);
    fclose(f);
    free(bits); DeleteObject(bmp); DeleteDC(mdc); ReleaseDC(NULL, sdc);
    return 0;
}
