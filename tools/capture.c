#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) return 1;
    int x = 0, y = 0, w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    if (argc >= 6) { x = _wtoi(argv[2]); y = _wtoi(argv[3]); w = _wtoi(argv[4]); h = _wtoi(argv[5]); }
    HDC sdc = GetDC(NULL);
    HDC mdc = CreateCompatibleDC(sdc);
    HBITMAP bmp = CreateCompatibleBitmap(sdc, w, h);
    SelectObject(mdc, bmp);
    BitBlt(mdc, 0, 0, w, h, sdc, x, y, SRCCOPY);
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
    FILE *f = _wfopen(argv[1], L"wb");
    if (!f) return 2;
    fwrite(&bf, sizeof(bf), 1, f);
    fwrite(&bi.bmiHeader, sizeof(BITMAPINFOHEADER), 1, f);
    fwrite(bits, stride, h, f);
    fclose(f);
    free(bits); DeleteObject(bmp); DeleteDC(mdc); ReleaseDC(NULL, sdc);
    return 0;
}
