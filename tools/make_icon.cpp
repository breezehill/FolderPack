// Generates assets/app.ico (multi-size, 32-bit DIB) and assets/icon_preview.png.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <cstdio>
#include <cstdint>
#include <vector>
#include <string>

using namespace Gdiplus;

static void AddRoundedRect(GraphicsPath& path, float x, float y, float w, float h, float r) {
    float d = r * 2.0f;
    path.AddArc(x, y, d, d, 180, 90);
    path.AddArc(x + w - d, y, d, d, 270, 90);
    path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    path.AddArc(x, y + h - d, d, d, 90, 90);
    path.CloseFigure();
}

static void DrawLogo(Graphics& g, float S) {
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    g.SetCompositingQuality(CompositingQualityHighQuality);

    // Background rounded square with diagonal gradient
    GraphicsPath bg;
    AddRoundedRect(bg, 8, 8, S - 16, S - 16, S * 0.215f);
    LinearGradientBrush grad(PointF(16, 12), PointF(S - 16, S - 12), Color(255, 64, 116, 255), Color(255, 98, 66, 232));
    g.FillPath(&grad, &bg);

    // Soft highlight in the top-left corner
    GraphicsPath hl;
    AddRoundedRect(hl, 8, 8, S - 16, S - 16, S * 0.215f);
    g.SetClip(&hl);
    SolidBrush glow(Color(38, 255, 255, 255));
    g.FillEllipse(&glow, -S * 0.28f, -S * 0.42f, S * 0.95f, S * 0.80f);
    SolidBrush shade(Color(30, 20, 10, 80));
    g.FillEllipse(&shade, S * 0.48f, S * 0.55f, S * 0.85f, S * 0.75f);
    g.ResetClip();

    // Isometric package box (three faces)
    PointF top[4] = { {128, 62}, {196, 99}, {128, 136}, {60, 99} };
    PointF left[4] = { {60, 99}, {128, 136}, {128, 212}, {60, 175} };
    PointF right[4] = { {196, 99}, {128, 136}, {128, 212}, {196, 175} };

    SolidBrush bTop(Color(255, 255, 255, 255));
    SolidBrush bLeft(Color(255, 232, 238, 255));
    SolidBrush bRight(Color(255, 200, 212, 255));
    SolidBrush seam(Color(70, 55, 48, 180));

    g.FillPolygon(&bLeft, left, 4);
    g.FillPolygon(&bRight, right, 4);
    g.FillPolygon(&bTop, top, 4);

    // Tape band across the top face
    PointF band[4] = { {100, 79}, {112, 72}, {180, 109}, {168, 116} };
    SolidBrush bandBrush(Color(90, 67, 56, 202));
    g.FillPolygon(&bandBrush, band, 4);

    // Upward arrow (release / launch) rising out of the box
    PointF arrow[7] = {
        { 128, 18 }, { 164, 60 }, { 142, 60 }, { 142, 108 }, { 114, 108 }, { 114, 60 }, { 92, 60 }
    };
    // subtle shadow
    {
        PointF sh[7];
        for (int i = 0; i < 7; ++i) sh[i] = PointF(arrow[i].X, arrow[i].Y + 5);
        SolidBrush sb(Color(45, 20, 16, 90));
        g.FillPolygon(&sb, sh, 7);
    }
    LinearGradientBrush arrowBrush(PointF(128, 16), PointF(128, 112), Color(255, 255, 232, 150), Color(255, 255, 178, 48));
    g.FillPolygon(&arrowBrush, arrow, 7);
}

static int GetEncoderClsid(const WCHAR* format, CLSID* pClsid) {
    UINT num = 0, size = 0;
    GetImageEncodersSize(&num, &size);
    if (size == 0) return -1;
    std::vector<BYTE> buf(size);
    ImageCodecInfo* info = (ImageCodecInfo*)buf.data();
    GetImageEncoders(num, size, info);
    for (UINT i = 0; i < num; ++i) {
        if (wcscmp(info[i].MimeType, format) == 0) { *pClsid = info[i].Clsid; return (int)i; }
    }
    return -1;
}

static bool WriteIcon(const std::wstring& icoPath, const std::vector<int>& sizes, Bitmap& master) {
    struct Img { int size; std::vector<uint8_t> dib; std::vector<uint8_t> mask; };
    std::vector<Img> imgs;

    for (int sz : sizes) {
        Bitmap small(sz, sz, PixelFormat32bppARGB);
        Graphics g(&small);
        g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
        g.SetSmoothingMode(SmoothingModeHighQuality);
        g.DrawImage(&master, Rect(0, 0, sz, sz), 0, 0, master.GetWidth(), master.GetHeight(), UnitPixel);
        g.Flush();

        Img img;
        img.size = sz;
        // top-down BGRA pixels
        std::vector<uint8_t> px((size_t)sz * sz * 4);
        Rect r(0, 0, sz, sz);
        BitmapData bd{};
        if (small.LockBits(&r, ImageLockModeRead, PixelFormat32bppARGB, &bd) != Ok) return false;
        for (int y = 0; y < sz; ++y) {
            memcpy(px.data() + (size_t)y * sz * 4, (uint8_t*)bd.Scan0 + (size_t)y * bd.Stride, (size_t)sz * 4);
        }
        small.UnlockBits(&bd);

        BITMAPINFOHEADER bi{};
        bi.biSize = sizeof(BITMAPINFOHEADER);
        bi.biWidth = sz;
        bi.biHeight = sz * 2; // XOR + AND
        bi.biPlanes = 1;
        bi.biBitCount = 32;
        bi.biCompression = BI_RGB;
        bi.biSizeImage = (DWORD)(sz * sz * 4);
        img.dib.resize(sizeof(bi));
        memcpy(img.dib.data(), &bi, sizeof(bi));
        // bottom-up rows
        for (int y = sz - 1; y >= 0; --y) {
            const uint8_t* row = px.data() + (size_t)y * sz * 4;
            img.dib.insert(img.dib.end(), row, row + (size_t)sz * 4);
        }
        // AND mask: 1 bit per pixel, rows padded to 4 bytes. 0 = use alpha.
        int maskStride = ((sz + 31) / 32) * 4;
        img.mask.assign((size_t)maskStride * sz, 0);
        // For fully transparent pixels set mask bit as well (legacy compatibility).
        for (int y = 0; y < sz; ++y) {
            for (int x = 0; x < sz; ++x) {
                uint8_t a = px[((size_t)(sz - 1 - y) * sz + x) * 4 + 3];
                if (a == 0) img.mask[(size_t)y * maskStride + x / 8] |= (uint8_t)(0x80 >> (x % 8));
            }
        }
        img.dib.insert(img.dib.end(), img.mask.begin(), img.mask.end());
        imgs.push_back(std::move(img));
    }

    FILE* f = _wfopen(icoPath.c_str(), L"wb");
    if (!f) return false;
    uint16_t zero = 0, type = 1, count = (uint16_t)imgs.size();
    fwrite(&zero, 2, 1, f); fwrite(&type, 2, 1, f); fwrite(&count, 2, 1, f);
    uint32_t offset = 6 + 16 * (uint32_t)imgs.size();
    for (auto& im : imgs) {
        uint8_t w = im.size >= 256 ? 0 : (uint8_t)im.size;
        uint8_t h = w;
        uint8_t colorCount = 0, reserved = 0;
        uint16_t planes = 1, bpp = 32;
        uint32_t bytes = (uint32_t)im.dib.size();
        fwrite(&w, 1, 1, f); fwrite(&h, 1, 1, f); fwrite(&colorCount, 1, 1, f); fwrite(&reserved, 1, 1, f);
        fwrite(&planes, 2, 1, f); fwrite(&bpp, 2, 1, f); fwrite(&bytes, 4, 1, f); fwrite(&offset, 4, 1, f);
        offset += bytes;
    }
    for (auto& im : imgs) fwrite(im.dib.data(), 1, im.dib.size(), f);
    fclose(f);
    return true;
}

int wmain(int argc, wchar_t** argv) {
    std::wstring outDir = argc > 1 ? argv[1] : L"assets";
    GdiplusStartupInput input;
    ULONG_PTR token = 0;
    if (GdiplusStartup(&token, &input, nullptr) != Ok) return 1;

    bool ok = false;
    {
        Bitmap master(256, 256, PixelFormat32bppARGB);
        {
            Graphics g(&master);
            g.Clear(Color(0, 0, 0, 0));
            DrawLogo(g, 256.0f);
        }
        ok = WriteIcon(outDir + L"\\app.ico", { 16, 20, 24, 32, 40, 48, 64, 128, 256 }, master);

        // The SFX stub carries its own copy of the logo only until the package is built: at pack
        // time those resources are replaced by the icon of the program that runs after extraction.
        // So the stub keeps just the sizes Windows actually asks a 32-48 px icon for, which keeps
        // ~360 KB of 128/256 px bitmaps out of every package that is built from it.
        ok = WriteIcon(outDir + L"\\stub.ico", { 16, 20, 24, 32, 48 }, master) && ok;

        // Preview on a light background
        Bitmap preview(384, 256, PixelFormat32bppARGB);
        Graphics g(&preview);
        g.Clear(Color(255, 245, 247, 251));
        g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        g.DrawImage(&master, Rect(32, 32, 192, 192), 0, 0, 256, 256, UnitPixel);
        g.DrawImage(&master, Rect(248, 48, 48, 48), 0, 0, 256, 256, UnitPixel);
        g.DrawImage(&master, Rect(248, 112, 32, 32), 0, 0, 256, 256, UnitPixel);
        g.DrawImage(&master, Rect(248, 160, 24, 24), 0, 0, 256, 256, UnitPixel);
        g.DrawImage(&master, Rect(248, 198, 16, 16), 0, 0, 256, 256, UnitPixel);
        CLSID pngClsid;
        if (GetEncoderClsid(L"image/png", &pngClsid) >= 0) preview.Save((outDir + L"\\icon_preview.png").c_str(), &pngClsid, nullptr);
    }

    GdiplusShutdown(token);
    wprintf(L"icon: %s\n", ok ? L"OK" : L"FAILED");
    return ok ? 0 : 2;
}
