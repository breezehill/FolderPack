// One-off helper: take the decorative frame off the WeChat account QR, so the code can sit on the
// About card's white panel without a second rounded rectangle inside it.
//
// The frame is a rounded outline drawn at the very edge of the picture, in WeChat green - the only
// green anywhere in the product. Rather than recolour it (a nested frame at a different radius
// looks like an accident) it is replaced with the same white as the quiet zone, leaving the panel's
// own border as the single frame. The detector is a loose green test, so it also catches the
// anti-aliased fringe; QR modules are neutral, and the centre badge is navy (b > g), so neither can
// match. A one pixel band around the edge is forced white as well, in case a fringe pixel survives.
//
//   g++ -O2 -municode -static -o tools/clean_qr.exe tools/clean_qr.cpp -lgdiplus -lole32 -luuid
//   tools/clean_qr.exe <in.png> <out.png>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <cstdio>
#include <cwchar>

using namespace Gdiplus;

static int GetEncoderClsid(const WCHAR* mime, CLSID* clsid) {
    UINT n = 0, size = 0;
    if (GetImageEncodersSize(&n, &size) != Ok || size == 0) return -1;
    ImageCodecInfo* info = (ImageCodecInfo*)new unsigned char[size];
    GetImageEncoders(n, size, info);
    for (UINT i = 0; i < n; i++) {
        if (wcscmp(info[i].MimeType, mime) == 0) {
            *clsid = info[i].Clsid;
            delete[] (unsigned char*)info;
            return 0;
        }
    }
    delete[] (unsigned char*)info;
    return -1;
}

// Green-tinted enough to be part of the frame? Saturated stroke and pale fringe both pass; white,
// grey, black and navy all fail.
static bool IsFrame(double r, double g, double b) {
    return g - r >= 5.0 && g - b >= 2.0;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        fwprintf(stderr, L"usage: clean_qr <in.png> <out.png>\n");
        return 2;
    }
    GdiplusStartupInput in;
    ULONG_PTR token = 0;
    if (GdiplusStartup(&token, &in, nullptr) != Ok) return 3;

    // Everything GDI+ owns stays in this block: the Bitmap destructors have to run before
    // GdiplusShutdown, or the process faults on the way out.
    int touched = 0, left = 0;
    {
        Bitmap src(argv[1]);
        if (src.GetLastStatus() != Ok) {
            fwprintf(stderr, L"cannot load image\n");
            GdiplusShutdown(token);
            return 4;
        }
        const int W = (int)src.GetWidth(), H = (int)src.GetHeight();
        Bitmap out(W, H, PixelFormat32bppARGB);
        if (out.GetLastStatus() != Ok) {
            GdiplusShutdown(token);
            return 5;
        }

        Rect r(0, 0, W, H);
        BitmapData sd{}, od{};
        if (src.LockBits(&r, ImageLockModeRead, PixelFormat32bppARGB, &sd) != Ok) {
            GdiplusShutdown(token);
            return 6;
        }
        if (out.LockBits(&r, ImageLockModeWrite, PixelFormat32bppARGB, &od) != Ok) {
            src.UnlockBits(&sd);
            GdiplusShutdown(token);
            return 7;
        }
        for (int y = 0; y < H; y++) {
            const BYTE* s = (const BYTE*)sd.Scan0 + (size_t)y * sd.Stride;
            BYTE* d = (BYTE*)od.Scan0 + (size_t)y * od.Stride;
            const bool edgeRow = (y == 0 || y == H - 1);
            for (int x = 0; x < W; x++, s += 4, d += 4) {
                const double b = s[0], g = s[1], rr = s[2];
                if (IsFrame(rr, g, b) || edgeRow || x == 0 || x == W - 1) {
                    if (IsFrame(rr, g, b)) touched++;
                    d[0] = d[1] = d[2] = 255;
                } else {
                    d[0] = (BYTE)b;
                    d[1] = (BYTE)g;
                    d[2] = (BYTE)rr;
                }
                d[3] = 255;
            }
        }
        out.UnlockBits(&od);
        src.UnlockBits(&sd);

        CLSID png;
        if (GetEncoderClsid(L"image/png", &png) != 0) {
            fwprintf(stderr, L"no PNG encoder\n");
            GdiplusShutdown(token);
            return 8;
        }
        if (out.Save(argv[2], &png, nullptr) != Ok) {
            fwprintf(stderr, L"cannot save %ls\n", argv[2]);
            GdiplusShutdown(token);
            return 9;
        }
        // Read back what was written: any green left means the detector missed a pixel, which is
        // worth knowing before this file replaces the real asset.
        BitmapData vd{};
        if (out.LockBits(&r, ImageLockModeRead, PixelFormat32bppARGB, &vd) == Ok) {
            for (int y = 0; y < H; y++) {
                const BYTE* p = (const BYTE*)vd.Scan0 + (size_t)y * vd.Stride;
                for (int x = 0; x < W; x++, p += 4)
                    if (IsFrame(p[2], p[1], p[0])) left++;
            }
            out.UnlockBits(&vd);
        }
        wprintf(L"%dx%d, %d frame pixels whitened, %d green left\n", W, H, touched, left);
    }
    GdiplusShutdown(token);
    return 0;
}
