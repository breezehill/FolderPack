#pragma once

#include "common.h"
#include <objidl.h>
#include <gdiplus.h>

using namespace fpk;

namespace ui {

using namespace Gdiplus;

// ---------- palette ----------
//
// One identity for every window of the product, taken from the publisher's colours: paper blue
// for the desktop, ink navy for the header and the primary action, ember orange for the single
// accent that has to pull the eye. Flat fills only - no gradients behind text, no glows, no
// translucent blobs - so a window reads like a printed form instead of a slide.
inline const Color kBg(255, 202, 225, 255); // #CAE1FF, the paper the cards sit on
inline const Color kCard(255, 255, 255);
inline const Color kBorder(255, 226, 232, 241);
inline const Color kBorderStrong(255, 208, 217, 230);
inline const Color kText(255, 16, 24, 40);
inline const Color kTextSecondary(255, 71, 84, 103);
inline const Color kTextMuted(255, 112, 124, 143);
// Ember (#C2410C). Dark enough to carry white text where it is used as a fill, warm enough to
// read as the brand rather than as an alert.
inline const Color kAccent(255, 194, 65, 12);
inline const Color kAccentHover(255, 168, 54, 10);
inline const Color kAccentPressed(255, 142, 45, 8);
inline const Color kAccentSoft(255, 255, 243, 235);
inline const Color kAccentBorder(255, 240, 199, 168);
// Ink navy: the header band and the primary button.
inline const Color kInk(255, 27, 48, 76);
inline const Color kInkHover(255, 35, 62, 97);
inline const Color kInkPressed(255, 19, 35, 56);
inline const Color kSuccess(255, 18, 183, 106);
inline const Color kSuccessDark(255, 3, 152, 85);
inline const Color kSuccessSoft(255, 236, 253, 243);
inline const Color kDanger(255, 217, 45, 32);
inline const Color kDangerSoft(255, 254, 243, 242);
inline const Color kHeaderA(255, 22, 35, 58);
inline const Color kHeaderB(255, 28, 50, 80);
inline const Color kWhite(255, 255, 255);
inline const Color kWhiteSoft(255, 199, 210, 229);

inline Color WithAlpha(const Color& c, BYTE a) { return Color(a, c.GetR(), c.GetG(), c.GetB()); }

// ---------- GDI+ helpers ----------
void AddRoundRect(GraphicsPath& path, float x, float y, float w, float h, float r);
void FillRoundRect(Graphics& g, float x, float y, float w, float h, float r, const Brush& b);
void DrawRoundRect(Graphics& g, float x, float y, float w, float h, float r, const Pen& p);
void DrawSoftShadow(Graphics& g, float x, float y, float w, float h, float r, int spread = 10, int alpha = 16);

enum class HAlign { Left, Center, Right };
enum class VAlign { Top, Middle, Bottom };

void DrawText(Graphics& g, const std::wstring& text, float x, float y, float w, float h,
              Font* font, const Color& color, HAlign ha = HAlign::Left, VAlign va = VAlign::Middle,
              bool ellipsis = false, bool pathEllipsis = false);
void DrawTextWrapped(Graphics& g, const std::wstring& text, float x, float y, float w, float h,
                     Font* font, const Color& color);

// Creates a UI font for the given language (logical pixels, not affected by DPI because the canvas is scaled).
Font* MakeFont(UiLang lang, float px, bool bold, bool mono = false);
const wchar_t* UiFontFamily(UiLang lang);

// ---------- vector artwork ----------
void DrawBrandMark(Graphics& g, RectF r);
void DrawFolderGlyph(Graphics& g, RectF r, const Color& back, const Color& front, const Color& line);
void DrawPackageGlyph(Graphics& g, RectF r, const Color& box, const Color& arrow);
void DrawCheckBadge(Graphics& g, RectF r, const Color& circle, const Color& tick);
void DrawWarnBadge(Graphics& g, RectF r, const Color& circle, const Color& mark);
void DrawPlayGlyph(Graphics& g, RectF r, const Color& color);
void DrawFolderOpenGlyph(Graphics& g, RectF r, const Color& color);
void DrawRefreshGlyph(Graphics& g, RectF r, const Color& color);
void DrawCloseGlyph(Graphics& g, RectF r, const Color& color);
void DrawChevronRight(Graphics& g, RectF r, const Color& color, float thickness = 2.0f);
void DrawPlusGlyph(Graphics& g, RectF r, const Color& color, float thickness = 2.0f);
void DrawSearchGlyph(Graphics& g, RectF r, const Color& color, float thickness = 1.8f);

// ---------- window / system helpers ----------
void ApplyWindowChrome(HWND hwnd, bool darkTitle, bool darkCaptionColor = true);
void CenterWindow(HWND hwnd, int windowW, int windowH);
// Modal dialogs and drop-down panels run their own message loop, and they must fetch through
// these rather than calling GetMessage themselves: a WM_QUIT delivered to a nested loop is
// otherwise consumed and lost, leaving the window unclosable.
// NextMessage: one message; false when the queue is finished (WM_QUIT re-posted, or an error).
bool NextMessage(MSG& msg);
// PumpUntil: every message until *done turns true.
void PumpUntil(bool* done);
float GetWindowScale(HWND hwnd);
UINT GetWindowDpi(HWND hwnd);

std::wstring PickFolder(HWND owner, const std::wstring& title, const std::wstring& initial);
std::wstring PickSaveExe(HWND owner, const std::wstring& title, const std::wstring& initialDir, const std::wstring& defaultName);
// `filter` is the human readable label of the first file type ("Programs (*.exe)"), `pattern` its
// semicolon separated list. The dialog always offers "All files" as the second type.
std::wstring PickOpenFile(HWND owner, const std::wstring& title, const std::wstring& initialDir,
                          const std::wstring& initialName, const wchar_t* filter,
                          const wchar_t* pattern = L"*.exe;*.bat;*.cmd;*.com");

struct BackBuffer {
    HDC hdc = nullptr;
    HBITMAP bmp = nullptr;
    HBITMAP old = nullptr;
    int w = 0, h = 0;
    void Ensure(HDC ref, int W, int H);
    void Destroy();
    ~BackBuffer() { Destroy(); }
};

HFONT MakeEditFont(UiLang lang, float px, float dpiScale);

} // namespace ui
