// One-off helper for eyeballing small artwork: crop a rectangle out of a PNG and blow it up with
// nearest-neighbour sampling, so anti-aliased edges and hairline strokes survive at screen scale.
//
//   g++ -O2 -municode -static -o tools/zoom.exe tools/zoom.cpp -lgdiplus -lole32 -luuid
//   tools/zoom.exe <in.png> <out.png> <x> <y> <w> <h> [scale]
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <cstdio>
#include <cwchar>
#include <cstdlib>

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

int wmain(int argc, wchar_t** argv) {
    if (argc < 7) {
        fwprintf(stderr, L"usage: zoom <in.png> <out.png> <x> <y> <w> <h> [scale]\n");
        return 2;
    }
    const int x = _wtoi(argv[3]), y = _wtoi(argv[4]);
    const int w = _wtoi(argv[5]), h = _wtoi(argv[6]);
    const int k = argc >= 8 ? _wtoi(argv[7]) : 4;

    GdiplusStartupInput in;
    ULONG_PTR token = 0;
    if (GdiplusStartup(&token, &in, nullptr) != Ok) return 3;
    int rc = 0;
    {
        Bitmap src(argv[1]);
        if (src.GetLastStatus() != Ok) {
            fwprintf(stderr, L"cannot load image\n");
            GdiplusShutdown(token);
            return 4;
        }
        Bitmap out(w * k, h * k, PixelFormat32bppARGB);
        {
            Graphics g(&out);
            g.SetInterpolationMode(InterpolationModeNearestNeighbor);
            g.SetPixelOffsetMode(PixelOffsetModeHalf);
            g.Clear(Color(255, 255, 255, 255));
            g.DrawImage(&src, Rect(0, 0, w * k, h * k), x, y, w, h, UnitPixel);
        }
        CLSID png;
        if (GetEncoderClsid(L"image/png", &png) != 0) {
            GdiplusShutdown(token);
            return 5;
        }
        if (out.Save(argv[2], &png, nullptr) != Ok) {
            fwprintf(stderr, L"cannot save %ls\n", argv[2]);
            GdiplusShutdown(token);
            return 6;
        }
        wprintf(L"%dx%d from (%d,%d) %dx%d\n", w * k, h * k, x, y, w, h);
    }
    GdiplusShutdown(token);
    return rc;
}
