#include "ui_util.h"
#include <shobjidl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <algorithm>

namespace ui {

void AddRoundRect(GraphicsPath& path, float x, float y, float w, float h, float r) {
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r < 0.01f) { path.AddRectangle(RectF(x, y, w, h)); return; }
    float d = r * 2.0f;
    path.AddArc(x, y, d, d, 180, 90);
    path.AddArc(x + w - d, y, d, d, 270, 90);
    path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    path.AddArc(x, y + h - d, d, d, 90, 90);
    path.CloseFigure();
}

void FillRoundRect(Graphics& g, float x, float y, float w, float h, float r, const Brush& b) {
    GraphicsPath p;
    AddRoundRect(p, x, y, w, h, r);
    g.FillPath(&b, &p);
}

void DrawRoundRect(Graphics& g, float x, float y, float w, float h, float r, const Pen& p) {
    GraphicsPath path;
    AddRoundRect(path, x, y, w, h, r);
    g.DrawPath(&p, &path);
}

void DrawSoftShadow(Graphics& g, float x, float y, float w, float h, float r, int spread, int alpha) {
    for (int i = spread; i >= 1; --i) {
        int a = alpha * (spread - i + 1) / (spread * (spread + 1) / 2);
        if (a < 1) a = 1;
        SolidBrush b(Color((BYTE)a, 15, 23, 42));
        FillRoundRect(g, x - i, y - i + 2.0f, w + i * 2.0f, h + i * 2.0f, r + i, b);
    }
}

void DrawText(Graphics& g, const std::wstring& text, float x, float y, float w, float h,
              Font* font, const Color& color, HAlign ha, VAlign va, bool ellipsis, bool pathEllipsis) {
    if (text.empty() || !font || w <= 0 || h <= 0) return;
    StringFormat fmt;
    fmt.SetAlignment(ha == HAlign::Left ? StringAlignmentNear : (ha == HAlign::Center ? StringAlignmentCenter : StringAlignmentFar));
    fmt.SetLineAlignment(va == VAlign::Top ? StringAlignmentNear : (va == VAlign::Middle ? StringAlignmentCenter : StringAlignmentFar));
    fmt.SetFormatFlags(StringFormatFlagsNoWrap);
    if (pathEllipsis) fmt.SetTrimming(StringTrimmingEllipsisPath);
    else if (ellipsis) fmt.SetTrimming(StringTrimmingEllipsisCharacter);
    else fmt.SetTrimming(StringTrimmingNone);
    SolidBrush brush(color);
    g.DrawString(text.c_str(), (INT)text.size(), font, RectF(x, y, w, h), &fmt, &brush);
}

void DrawTextWrapped(Graphics& g, const std::wstring& text, float x, float y, float w, float h,
                     Font* font, const Color& color) {
    if (text.empty() || !font) return;
    StringFormat fmt;
    fmt.SetAlignment(StringAlignmentNear);
    fmt.SetLineAlignment(StringAlignmentNear);
    fmt.SetFormatFlags(StringFormatFlagsLineLimit);
    fmt.SetTrimming(StringTrimmingEllipsisWord);
    SolidBrush brush(color);
    g.DrawString(text.c_str(), (INT)text.size(), font, RectF(x, y, w, h), &fmt, &brush);
}

const wchar_t* UiFontFamily(UiLang lang) {
    return lang == UiLang::Zh ? L"Microsoft YaHei UI" : L"Segoe UI";
}

Font* MakeFont(UiLang lang, float px, bool bold, bool mono) {
    const wchar_t* candidates[6];
    int n = 0;
    if (mono) {
        candidates[n++] = L"Consolas";
        candidates[n++] = L"Cascadia Mono";
        candidates[n++] = L"Courier New";
    } else if (lang == UiLang::Zh) {
        candidates[n++] = L"Microsoft YaHei UI";
        candidates[n++] = L"Microsoft YaHei";
        candidates[n++] = L"SimHei";
        candidates[n++] = L"SimSun";
        candidates[n++] = L"Segoe UI";
    } else {
        candidates[n++] = L"Segoe UI";
        candidates[n++] = L"Tahoma";
        candidates[n++] = L"Microsoft YaHei UI";
        candidates[n++] = L"Arial";
    }
    for (int i = 0; i < n; ++i) {
        Font* f = new Font(candidates[i], px, bold ? FontStyleBold : FontStyleRegular, UnitPixel);
        if (f->GetLastStatus() == Ok) return f;
        delete f;
    }
    return new Font(FontFamily::GenericSansSerif(), px, bold ? FontStyleBold : FontStyleRegular, UnitPixel);
}

// ---------------------------------------------------------------------------
// Vector artwork
// ---------------------------------------------------------------------------

void DrawBrandMark(Graphics& g, RectF r) {
    auto X = [&](float v) { return r.X + v * r.Width / 256.0f; };
    auto Y = [&](float v) { return r.Y + v * r.Height / 256.0f; };
    GraphicsState st = g.Save();
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);

    // The publisher's mark: an ember tile with a flame cut out of it. Flat, one fill, no shading -
    // it still reads as the same shape at 20px in the taskbar, which is the whole point of a mark.
    GraphicsPath tile;
    AddRoundRect(tile, r.X, r.Y, r.Width, r.Height, r.Width * 0.235f);
    SolidBrush fill(Color(255, 198, 80, 16));
    g.FillPath(&fill, &tile);

    // Flame: tip leaning right, waist pulled in on the left so the silhouette is not a symmetric
    // teardrop. Curves are placed by eye in a 256 unit box and scaled with the rect.
    GraphicsPath flame;
    flame.StartFigure();
    flame.AddBezier(PointF(X(146), Y(30)), PointF(X(152), Y(86)), PointF(X(198), Y(118)), PointF(X(198), Y(160)));
    flame.AddBezier(PointF(X(198), Y(160)), PointF(X(198), Y(198)), PointF(X(168), Y(222)), PointF(X(128), Y(222)));
    flame.AddBezier(PointF(X(128), Y(222)), PointF(X(88), Y(222)), PointF(X(58), Y(198)), PointF(X(58), Y(160)));
    flame.AddBezier(PointF(X(58), Y(160)), PointF(X(58), Y(130)), PointF(X(72), Y(112)), PointF(X(86), Y(92)));
    flame.AddBezier(PointF(X(86), Y(92)), PointF(X(92), Y(118)), PointF(X(106), Y(130)), PointF(X(118), Y(134)));
    flame.AddBezier(PointF(X(118), Y(134)), PointF(X(110), Y(104)), PointF(X(118), Y(62)), PointF(X(146), Y(30)));
    flame.CloseFigure();
    SolidBrush paper(Color(255, 255, 255, 255));
    g.FillPath(&paper, &flame);

    g.Restore(st);
}


void DrawFolderGlyph(Graphics& g, RectF r, const Color& back, const Color& front, const Color& line) {
    GraphicsState st = g.Save();
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    float x = r.X, y = r.Y, w = r.Width, h = r.Height;
    // tab
    GraphicsPath tab;
    AddRoundRect(tab, x + w * 0.04f, y + h * 0.12f, w * 0.42f, h * 0.28f, h * 0.10f);
    SolidBrush bBack(back);
    g.FillPath(&bBack, &tab);
    // body
    GraphicsPath body;
    AddRoundRect(body, x + w * 0.02f, y + h * 0.26f, w * 0.96f, h * 0.60f, h * 0.13f);
    g.FillPath(&bBack, &body);
    // front flap
    GraphicsPath frontPath;
    AddRoundRect(frontPath, x + w * 0.02f, y + h * 0.38f, w * 0.96f, h * 0.50f, h * 0.13f);
    SolidBrush bFront(front);
    g.FillPath(&bFront, &frontPath);
    Pen p(line, 1.4f);
    g.DrawPath(&p, &frontPath);
    g.Restore(st);
}

void DrawPackageGlyph(Graphics& g, RectF r, const Color& box, const Color& arrow) {
    GraphicsState st = g.Save();
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    float x = r.X, y = r.Y, w = r.Width, h = r.Height;
    PointF top[4] = { {x + w * 0.5f, y + h * 0.34f}, {x + w * 0.94f, y + h * 0.58f}, {x + w * 0.5f, y + h * 0.82f}, {x + w * 0.06f, y + h * 0.58f} };
    PointF left[4] = { {x + w * 0.06f, y + h * 0.58f}, {x + w * 0.5f, y + h * 0.82f}, {x + w * 0.5f, y + h * 0.96f}, {x + w * 0.06f, y + h * 0.72f} };
    PointF right[4] = { {x + w * 0.94f, y + h * 0.58f}, {x + w * 0.5f, y + h * 0.82f}, {x + w * 0.5f, y + h * 0.96f}, {x + w * 0.94f, y + h * 0.72f} };
    SolidBrush bTop(WithAlpha(box, 255));
    SolidBrush bLeft(WithAlpha(box, 200));
    SolidBrush bRight(WithAlpha(box, 140));
    g.FillPolygon(&bLeft, left, 4);
    g.FillPolygon(&bRight, right, 4);
    g.FillPolygon(&bTop, top, 4);
    // upward arrow
    PointF ar[7] = {
        {x + w * 0.5f, y + h * 0.02f}, {x + w * 0.75f, y + h * 0.30f}, {x + w * 0.60f, y + h * 0.30f},
        {x + w * 0.60f, y + h * 0.62f}, {x + w * 0.40f, y + h * 0.62f}, {x + w * 0.40f, y + h * 0.30f}, {x + w * 0.25f, y + h * 0.30f}
    };
    SolidBrush bArrow(arrow);
    g.FillPolygon(&bArrow, ar, 7);
    g.Restore(st);
}

void DrawCheckBadge(Graphics& g, RectF r, const Color& circle, const Color& tick) {
    GraphicsState st = g.Save();
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    SolidBrush b(circle);
    g.FillEllipse(&b, r);
    Pen p(tick, r.Width * 0.105f);
    p.SetStartCap(LineCapRound);
    p.SetEndCap(LineCapRound);
    p.SetLineJoin(LineJoinRound);
    PointF pts[3] = {
        { r.X + r.Width * 0.27f, r.Y + r.Height * 0.52f },
        { r.X + r.Width * 0.44f, r.Y + r.Height * 0.69f },
        { r.X + r.Width * 0.74f, r.Y + r.Height * 0.35f }
    };
    g.DrawLines(&p, pts, 3);
    g.Restore(st);
}

void DrawWarnBadge(Graphics& g, RectF r, const Color& circle, const Color& mark) {
    GraphicsState st = g.Save();
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    SolidBrush b(circle);
    g.FillEllipse(&b, r);
    Pen p(mark, r.Width * 0.10f);
    p.SetStartCap(LineCapRound);
    p.SetEndCap(LineCapRound);
    float cx = r.X + r.Width * 0.5f;
    g.DrawLine(&p, cx, r.Y + r.Height * 0.25f, cx, r.Y + r.Height * 0.56f);
    SolidBrush mb(mark);
    g.FillEllipse(&mb, cx - r.Width * 0.06f, r.Y + r.Height * 0.68f, r.Width * 0.12f, r.Height * 0.12f);
    g.Restore(st);
}

void DrawPlayGlyph(Graphics& g, RectF r, const Color& color) {
    GraphicsState st = g.Save();
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    float cx = r.X + r.Width * 0.56f, cy = r.Y + r.Height * 0.5f;
    float hw = r.Width * 0.34f, hh = r.Height * 0.38f;
    PointF pts[3] = { {cx - hw * 0.8f, cy - hh}, {cx + hw, cy}, {cx - hw * 0.8f, cy + hh} };
    SolidBrush b(color);
    g.FillPolygon(&b, pts, 3);
    g.Restore(st);
}

void DrawFolderOpenGlyph(Graphics& g, RectF r, const Color& color) {
    GraphicsState st = g.Save();
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    float x = r.X, y = r.Y, w = r.Width, h = r.Height;
    Pen p(color, 1.7f);
    p.SetLineJoin(LineJoinRound);
    // back
    PointF back[7] = {
        {x + w * 0.08f, y + h * 0.82f}, {x + w * 0.08f, y + h * 0.24f}, {x + w * 0.40f, y + h * 0.24f},
        {x + w * 0.50f, y + h * 0.38f}, {x + w * 0.86f, y + h * 0.38f}, {x + w * 0.86f, y + h * 0.50f}
    };
    g.DrawLines(&p, back, 6);
    // front (slanted)
    PointF front[4] = {
        {x + w * 0.08f, y + h * 0.82f}, {x + w * 0.22f, y + h * 0.50f}, {x + w * 0.96f, y + h * 0.50f}, {x + w * 0.82f, y + h * 0.82f}
    };
    g.DrawPolygon(&p, front, 4);
    g.Restore(st);
}

void DrawRefreshGlyph(Graphics& g, RectF r, const Color& color) {
    GraphicsState st = g.Save();
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    Pen p(color, 1.8f);
    p.SetStartCap(LineCapRound);
    p.SetEndCap(LineCapRound);
    float cx = r.X + r.Width / 2, cy = r.Y + r.Height / 2;
    float rad = std::min(r.Width, r.Height) * 0.36f;
    g.DrawArc(&p, cx - rad, cy - rad, rad * 2, rad * 2, -40, 290);
    // arrow head at the start of arc (~ -40 deg)
    float ang = -40.0f * 3.14159265f / 180.0f;
    float ax = cx + cosf(ang) * rad, ay = cy + sinf(ang) * rad;
    PointF head[3] = { {ax + r.Width * 0.20f, ay - r.Height * 0.03f}, {ax - r.Width * 0.02f, ay - r.Height * 0.16f}, {ax + r.Width * 0.06f, ay + r.Height * 0.12f} };
    SolidBrush b(color);
    g.FillPolygon(&b, head, 3);
    g.Restore(st);
}

void DrawCloseGlyph(Graphics& g, RectF r, const Color& color) {
    GraphicsState st = g.Save();
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    Pen p(color, 1.9f);
    p.SetStartCap(LineCapRound);
    p.SetEndCap(LineCapRound);
    float cx = r.X + r.Width / 2, cy = r.Y + r.Height / 2, d = std::min(r.Width, r.Height) * 0.24f;
    g.DrawLine(&p, cx - d, cy - d, cx + d, cy + d);
    g.DrawLine(&p, cx + d, cy - d, cx - d, cy + d);
    g.Restore(st);
}

void DrawChevronRight(Graphics& g, RectF r, const Color& color, float thickness) {
    GraphicsState st = g.Save();
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    Pen p(color, thickness);
    p.SetStartCap(LineCapRound);
    p.SetEndCap(LineCapRound);
    PointF pts[3] = {
        { r.X + r.Width * 0.32f, r.Y + r.Height * 0.22f },
        { r.X + r.Width * 0.68f, r.Y + r.Height * 0.5f },
        { r.X + r.Width * 0.32f, r.Y + r.Height * 0.78f }
    };
    g.DrawLines(&p, pts, 3);
    g.Restore(st);
}

void DrawPlusGlyph(Graphics& g, RectF r, const Color& color, float thickness) {
    GraphicsState st = g.Save();
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    Pen p(color, thickness);
    p.SetStartCap(LineCapRound);
    p.SetEndCap(LineCapRound);
    float cx = r.X + r.Width / 2, cy = r.Y + r.Height / 2, d = std::min(r.Width, r.Height) * 0.28f;
    g.DrawLine(&p, cx - d, cy, cx + d, cy);
    g.DrawLine(&p, cx, cy - d, cx, cy + d);
    g.Restore(st);
}

void DrawSearchGlyph(Graphics& g, RectF r, const Color& color, float thickness) {
    GraphicsState st = g.Save();
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    Pen p(color, thickness);
    p.SetStartCap(LineCapRound);
    p.SetEndCap(LineCapRound);
    float x = r.X, y = r.Y, w = r.Width, h = r.Height;
    g.DrawEllipse(&p, x + w * 0.10f, y + h * 0.10f, w * 0.56f, h * 0.56f);
    g.DrawLine(&p, x + w * 0.60f, y + h * 0.60f, x + w * 0.88f, y + h * 0.88f);
    g.Restore(st);
}

// ---------------------------------------------------------------------------
// System helpers
// ---------------------------------------------------------------------------

UINT GetWindowDpi(HWND hwnd) {
    typedef UINT(WINAPI* GetDpiForWindowFn)(HWND);
    static GetDpiForWindowFn fn = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        HMODULE u = GetModuleHandleW(L"user32.dll");
        if (u) fn = (GetDpiForWindowFn)(void*)GetProcAddress(u, "GetDpiForWindow");
    }
    if (fn && hwnd) {
        UINT d = fn(hwnd);
        if (d >= 72) return d;
    }
    HDC dc = GetDC(hwnd);
    UINT d = dc ? (UINT)GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(hwnd, dc);
    return d >= 72 ? d : 96;
}

float GetWindowScale(HWND hwnd) {
    return (float)GetWindowDpi(hwnd) / 96.0f;
}

bool NextMessage(MSG& msg) {
    const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
    if (got == 0) {
        // WM_QUIT was already taken off the queue by GetMessage. A nested loop that just stopped
        // here would swallow it and leave the outermost loop waiting for a quit message that no
        // longer exists - the window would survive a close requested from inside a dialog. Put the
        // flag back so the loop that owns the queue still sees it.
        PostQuitMessage((int)msg.wParam);
        return false;
    }
    return got > 0; // a GetMessage error ends the loop rather than spinning on the same failure
}

void PumpUntil(bool* done) {
    MSG msg;
    while (!(done && *done) && NextMessage(msg)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

void ApplyWindowChrome(HWND hwnd, bool darkTitle, bool darkCaptionColor) {
    BOOL dark = darkTitle ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark)))) {
        DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
    }
    DWORD corner = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33, &corner, sizeof(corner));
    if (darkTitle && darkCaptionColor) {
        COLORREF cap = RGB(13, 20, 38);
        COLORREF txt = RGB(255, 255, 255);
        if (SUCCEEDED(DwmSetWindowAttribute(hwnd, 35, &cap, sizeof(cap)))) {
            DwmSetWindowAttribute(hwnd, 36, &txt, sizeof(txt));
        }
    }
}

void CenterWindow(HWND hwnd, int windowW, int windowH) {
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int x = wa.left + ((wa.right - wa.left) - windowW) / 2;
    int y = wa.top + ((wa.bottom - wa.top) - windowH) / 2;
    if (x < wa.left) x = wa.left;
    if (y < wa.top) y = wa.top;
    SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void BackBuffer::Ensure(HDC ref, int W, int H) {
    if (W <= 0 || H <= 0) return;
    if (hdc && bmp && w == W && h == H) return;
    Destroy();
    hdc = CreateCompatibleDC(ref);
    bmp = CreateCompatibleBitmap(ref, W, H);
    old = (HBITMAP)SelectObject(hdc, bmp);
    w = W;
    h = H;
}

void BackBuffer::Destroy() {
    if (hdc) {
        if (old) SelectObject(hdc, old);
        if (bmp) DeleteObject(bmp);
        DeleteDC(hdc);
    }
    hdc = nullptr; bmp = nullptr; old = nullptr; w = h = 0;
}

HFONT MakeEditFont(UiLang lang, float px, float dpiScale) {
    const wchar_t* fam = lang == UiLang::Zh ? L"Microsoft YaHei UI" : L"Segoe UI";
    return CreateFontW(-(int)(px * dpiScale + 0.5f), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, fam);
}

// ---------------------------------------------------------------------------
// Shell file dialogs
// ---------------------------------------------------------------------------

static void SetDialogFolder(IFileDialog* dlg, const std::wstring& dir) {
    if (dir.empty()) return;
    IShellItem* item = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(dir.c_str(), nullptr, IID_IShellItem, (void**)&item)) && item) {
        dlg->SetFolder(item);
        dlg->SetDefaultFolder(item);
        item->Release();
    }
}

std::wstring PickFolder(HWND owner, const std::wstring& title, const std::wstring& initial) {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return L"";
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dlg->SetTitle(title.c_str());
    SetDialogFolder(dlg, initial);
    std::wstring result;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                result = path;
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    return result;
}

std::wstring PickSaveExe(HWND owner, const std::wstring& title, const std::wstring& initialDir, const std::wstring& defaultName) {
    IFileSaveDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return L"";
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_OVERWRITEPROMPT | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dlg->SetTitle(title.c_str());
    COMDLG_FILTERSPEC filter = { L"Single-file program (*.exe)", L"*.exe" };
    dlg->SetFileTypes(1, &filter);
    dlg->SetDefaultExtension(L"exe");
    dlg->SetFileName(defaultName.c_str());
    SetDialogFolder(dlg, initialDir);
    std::wstring result;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                result = path;
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    if (!result.empty()) result = EnsureExtension(result, L".exe");
    return result;
}

std::wstring PickOpenFile(HWND owner, const std::wstring& title, const std::wstring& initialDir, const std::wstring& initialName, const wchar_t* filter, const wchar_t* pattern) {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return L"";
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dlg->SetTitle(title.c_str());
    if (filter) {
        COMDLG_FILTERSPEC filters[2] = {
            { filter, pattern ? pattern : L"*.exe;*.bat;*.cmd;*.com" },
            { L"All files (*.*)", L"*.*" }
        };
        dlg->SetFileTypes(2, filters);
        dlg->SetFileTypeIndex(1);
    }
    if (!initialName.empty()) dlg->SetFileName(initialName.c_str());
    SetDialogFolder(dlg, initialDir);
    std::wstring result;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                result = path;
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    return result;
}

} // namespace ui
