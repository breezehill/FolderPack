// shot <window-class> <out.bmp>  - find a window by class name and save a PrintWindow screenshot.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

static HWND g_found = NULL;
static const wchar_t* g_cls = NULL;

static BOOL CALLBACK enum_proc(HWND h, LPARAM lp) {
    (void)lp;
    wchar_t buf[128];
    GetClassNameW(h, buf, 128);
    if (IsWindowVisible(h) && wcscmp(buf, g_cls) == 0) { g_found = h; return FALSE; }
    return TRUE;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) { wprintf(L"usage: shot <class> <out.bmp>\n"); return 1; }
    g_cls = argv[1];
    EnumWindows(enum_proc, 0);
    if (!g_found) { wprintf(L"not found\n"); return 2; }
    RECT r;
    GetWindowRect(g_found, &r);
    int w = r.right - r.left, h = r.bottom - r.top;
    HDC sdc = GetDC(NULL);
    HDC mdc = CreateCompatibleDC(sdc);
    HBITMAP bmp = CreateCompatibleBitmap(sdc, w, h);
    SelectObject(mdc, bmp);
    BOOL ok = PrintWindow(g_found, mdc, 2);
    if (!ok) ok = PrintWindow(g_found, mdc, 0);
    BITMAPINFO bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;
    int stride = ((w * 3 + 3) & ~3);
    unsigned char* bits = (unsigned char*)malloc((size_t)stride * h);
    GetDIBits(mdc, bmp, 0, h, bits, &bi, DIB_RGB_COLORS);
    BITMAPFILEHEADER bf;
    ZeroMemory(&bf, sizeof(bf));
    bf.bfType = 0x4D42;
    bf.bfOffBits = sizeof(bf) + sizeof(BITMAPINFOHEADER);
    bf.bfSize = bf.bfOffBits + stride * h;
    FILE* f = _wfopen(argv[2], L"wb");
    if (!f) { wprintf(L"cannot write %s\n", argv[2]); return 3; }
    fwrite(&bf, sizeof(bf), 1, f);
    fwrite(&bi.bmiHeader, sizeof(BITMAPINFOHEADER), 1, f);
    fwrite(bits, 1, (size_t)stride * h, f);
    fclose(f);
    wprintf(L"hwnd=%p size=%dx%d print=%d -> %s\n", (void*)g_found, w, h, ok, argv[2]);
    free(bits);
    DeleteObject(bmp);
    DeleteDC(mdc);
    ReleaseDC(NULL, sdc);
    return 0;
}
