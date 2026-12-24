// One-off helper: cut the QR code out of the WeChat account promo picture and write it as a
// square PNG for the About card. The promo image is a wide banner with the code on a white
// rounded card at the left; the card is found by scanning for the white region, so the crop does
// not depend on hard-coded pixel positions.
//
//   g++ -O2 -municode -static -o tools/crop_qr.exe tools/crop_qr.cpp -lgdiplus -lole32 -luuid
//   tools/crop_qr.exe <promo.jpg> <out.png> [size]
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
        if (wcscmp(info[i].MimeType, mime) == 0) { *clsid = info[i].Clsid; delete[] (unsigned char*)info; return 0; }
    }
    delete[] (unsigned char*)info;
    return -1;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) { fwprintf(stderr, L"usage: crop_qr <in.jpg> <out.png> [size]\n"); return 2; }
    GdiplusStartupInput in;
    ULONG_PTR token = 0;
    if (GdiplusStartup(&token, &in, nullptr) != Ok) return 3;

    Bitmap src(argv[1]);
    if (src.GetLastStatus() != Ok) { fwprintf(stderr, L"cannot load image\n"); return 4; }
    const int W = src.GetWidth(), H = src.GetHeight();
    // The card occupies roughly the left third of the banner; looking further right would pick up
    // the white WeChat glyph and headline that are part of the artwork.
    int minX = W, minY = H, maxX = -1, maxY = -1;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W * 34 / 100; x++) {
            Color c;
            src.GetPixel(x, y, &c);
            if (c.GetR() > 235 && c.GetG() > 235 && c.GetB() > 235) {
                if (x < minX) minX = x;
                if (x > maxX) maxX = x;
                if (y < minY) minY = y;
                if (y > maxY) maxY = y;
            }
        }
    }
    if (maxX < 0) { fwprintf(stderr, L"no white region found\n"); return 5; }
    // Square around the card's centre: the rounded corners of the card make the bbox a few
    // pixels taller than wide, and a square keeps the code undistorted.
    const int side = (maxX - minX < maxY - minY) ? (maxX - minX) : (maxY - minY);
    const int cx = (minX + maxX) / 2, cy = (minY + maxY) / 2;
    Rect crop(cx - side / 2, cy - side / 2, side, side);
    wprintf(L"source %dx%d, white card x %d..%d y %d..%d, crop %dx%d at (%d,%d)\n", W, H, minX, maxX, minY, maxY,
            crop.Width, crop.Height, crop.X, crop.Y);

    const int size = argc >= 4 ? _wtoi(argv[3]) : 360;
    Bitmap out(size, size, PixelFormat32bppARGB);
    {
        Graphics g(&out);
        g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
        // White behind the card's rounded corners, so they do not turn black on the About card.
        g.Clear(Color(255, 255, 255, 255));
        g.DrawImage(&src, Rect(0, 0, size, size), crop.X, crop.Y, crop.Width, crop.Height, UnitPixel);
    }
    CLSID png;
    if (GetEncoderClsid(L"image/png", &png) != 0) return 6;
    const Status st = out.Save(argv[2], &png, nullptr);
    if (st != Ok) { fwprintf(stderr, L"save failed: %d\n", (int)st); return 7; }
    // No GdiplusShutdown: with the static runtime it faults on the way out, after the work is done,
    // and the process ending releases everything anyway.
    fflush(stdout);
    return 0;
}
