// Drop-down panel for the "extract to" field.
//
// It is a real popup window rather than something painted into the builder's canvas: the field it
// belongs to has a live EDIT child control, and an EDIT always paints on top of its parent, so a
// panel drawn inside the main window would be clipped by it. The panel owns a modal message loop
// (like TrackPopupMenu) and hands back the chosen row index.

#include "combo_menu.h"

#include <algorithm>
#include <windowsx.h>

namespace ui {
namespace {

const wchar_t* const kClass = L"FolderPackComboMenuClass";

constexpr float kPadX = 8.0f;     // inner padding, left and right
constexpr float kPadY = 6.0f;     // inner padding, top and bottom
// One choice is two stacked lines: a 17 px label over a 15 px path. 33 px keeps 1 px of air
// between them, and is what makes the full destination list (3 group titles + 14 choices) fit
// above the field on a 1080p work area without scrolling.
constexpr float kRowH = 33.0f;
constexpr float kHeaderH = 21.0f; // group title
constexpr float kMaxH = 620.0f;   // beyond this the list scrolls
constexpr float kMinH = 84.0f;    // floor, so a cramped work area still leaves a usable list
constexpr float kRadius = 12.0f;
constexpr float kGap = 6.0f;      // distance between the field and the panel

inline const Color kWarn(255, 180, 83, 9);

struct MenuState {
    const std::vector<ComboRow>* rows = nullptr;
    Font* labelFont = nullptr;
    Font* hintFont = nullptr;
    Font* headerFont = nullptr;
    float scale = 1.0f;
    float width = 0.0f;
    float height = 0.0f;
    float contentH = 0.0f;
    float viewH = 0.0f;
    float scroll = 0.0f;
    int hover = -1;
    int result = -1;
    bool done = false;
    BackBuffer bb;
};

float RowHeight(const ComboRow& r) { return r.kind == ComboRow::Header ? kHeaderH : kRowH; }

float ContentHeight(const std::vector<ComboRow>& rows) {
    float h = 0.0f;
    for (const auto& r : rows) h += RowHeight(r);
    return h;
}

float RowTop(const std::vector<ComboRow>& rows, int index) {
    float y = 0.0f;
    for (int i = 0; i < index && i < (int)rows.size(); ++i) y += RowHeight(rows[i]);
    return y;
}

// Row under the pointer, or -1 when the pointer is on a group title or outside the list.
int RowAtY(const MenuState& s, float y) {
    const auto& rows = *s.rows;
    float yy = y - kPadY + s.scroll;
    if (yy < 0.0f) return -1;
    float acc = 0.0f;
    for (size_t i = 0; i < rows.size(); ++i) {
        float h = RowHeight(rows[i]);
        if (yy < acc + h) return rows[i].kind == ComboRow::Header ? -1 : (int)i;
        acc += h;
    }
    return -1;
}

void ClampScroll(MenuState& s) {
    float maxScroll = std::max(0.0f, s.contentH - s.viewH);
    s.scroll = std::min(std::max(s.scroll, 0.0f), maxScroll);
}

void EnsureVisible(MenuState& s, int index) {
    if (!s.rows || index < 0 || index >= (int)s.rows->size()) return;
    float top = RowTop(*s.rows, index);
    float bottom = top + RowHeight((*s.rows)[index]);
    if (top < s.scroll) s.scroll = top;
    else if (bottom > s.scroll + s.viewH) s.scroll = bottom - s.viewH;
    ClampScroll(s);
}

// Next choice in the given direction, skipping group titles. Returns `from` when there is none.
int NextChoice(const MenuState& s, int from, int dir) {
    const auto& rows = *s.rows;
    for (int i = from + dir; i >= 0 && i < (int)rows.size(); i += dir) {
        if (rows[i].kind == ComboRow::Choice) return i;
    }
    return from;
}

void PaintMenu(MenuState& s, HDC dc, int W, int H) {
    s.bb.Ensure(dc, W, H);
    if (!s.bb.hdc) return;
    Graphics g(s.bb.hdc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.ScaleTransform(s.scale, s.scale);

    const float w = s.width, h = s.height;
    SolidBrush bg(kWhite);
    FillRoundRect(g, 0.0f, 0.0f, w, h, kRadius, bg);
    Pen border(kBorderStrong, 1.0f);
    DrawRoundRect(g, 0.5f, 0.5f, w - 1.0f, h - 1.0f, kRadius, border);

    const auto& rows = *s.rows;
    const float top = kPadY;
    float y = top - s.scroll;

    GraphicsState saved = g.Save();
    g.SetClip(RectF(kPadX * 0.5f, top, w - kPadX, s.viewH));
    for (size_t i = 0; i < rows.size(); ++i) {
        const ComboRow& r = rows[i];
        const float rh = RowHeight(r);
        if (y + rh > top && y < top + s.viewH) {
            if (r.kind == ComboRow::Header) {
                DrawText(g, r.label, kPadX + 10.0f, y + 3.0f, w - kPadX * 2.0f - 20.0f, rh - 6.0f,
                         s.headerFont, kTextMuted, HAlign::Left, VAlign::Middle, true);
            } else {
                const bool hov = (int)i == s.hover;
                if (hov) {
                    SolidBrush hb(kAccentSoft);
                    FillRoundRect(g, kPadX, y + 1.5f, w - kPadX * 2.0f, rh - 3.0f, 8.0f, hb);
                }
                const float metaW = r.meta.empty() ? 0.0f : 116.0f;
                const float textX = kPadX + 12.0f;
                const float textW = w - kPadX * 2.0f - 24.0f - metaW;
                DrawText(g, r.label, textX, y + 1.0f, textW, 17.0f, s.labelFont,
                         hov ? kAccent : kText, HAlign::Left, VAlign::Middle, true);
                if (!r.meta.empty()) {
                    DrawText(g, r.meta, textX + textW, y + 1.0f, metaW - 10.0f, 17.0f, s.hintFont,
                             r.warn ? kWarn : kTextMuted, HAlign::Right, VAlign::Middle, true);
                }
                if (!r.hint.empty()) {
                    DrawText(g, r.hint, textX, y + 17.0f, w - kPadX * 2.0f - 24.0f, 15.0f, s.hintFont,
                             hov ? Color(255, 90, 110, 165) : kTextMuted, HAlign::Left, VAlign::Middle,
                             true, true);
                }
            }
        }
        y += rh;
    }
    g.Restore(saved);

    // Scroll indicator: proportional, only when the list does not fit.
    if (s.contentH > s.viewH + 0.5f) {
        const float trackX = w - 7.0f;
        const float thumbH = std::max(26.0f, s.viewH * s.viewH / s.contentH);
        const float maxScroll = s.contentH - s.viewH;
        const float t = maxScroll > 0.0f ? s.scroll / maxScroll : 0.0f;
        SolidBrush tb(Color(255, 234, 238, 244));
        FillRoundRect(g, trackX, top, 4.0f, s.viewH, 2.0f, tb);
        SolidBrush thb(Color(255, 186, 197, 214));
        FillRoundRect(g, trackX, top + (s.viewH - thumbH) * t, 4.0f, thumbH, 2.0f, thb);
    }

    BitBlt(dc, 0, 0, W, H, s.bb.hdc, 0, 0, SRCCOPY);
}

LRESULT CALLBACK MenuProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    MenuState* s = (MenuState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return TRUE;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        if (s) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            PaintMenu(*s, dc, rc.right, rc.bottom);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (!s) break;
        float x = (float)GET_X_LPARAM(lp) / s->scale;
        float y = (float)GET_Y_LPARAM(lp) / s->scale;
        bool inside = x >= 0.0f && x <= s->width && y >= kPadY && y <= kPadY + s->viewH;
        int hover = inside ? RowAtY(*s, y) : -1;
        if (hover != s->hover) {
            s->hover = hover;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        if (!s) break;
        float x = (float)GET_X_LPARAM(lp) / s->scale;
        float y = (float)GET_Y_LPARAM(lp) / s->scale;
        if (x < 0.0f || x > s->width || y < 0.0f || y > s->height) {
            s->done = true; // click outside: dismiss, exactly like a native combo box
            return 0;
        }
        if (x > s->width - 16.0f && s->contentH > s->viewH) {
            // Clicking the scroll track pages the list instead of choosing something.
            float mid = kPadY + s->viewH / 2.0f;
            s->scroll += (y < mid ? -1.0f : 1.0f) * s->viewH * 0.8f;
            ClampScroll(*s);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        int row = RowAtY(*s, y);
        if (row >= 0) {
            s->result = row;
            s->done = true;
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        if (!s) break;
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        s->scroll -= (float)delta / (float)WHEEL_DELTA * kRowH * 3.0f;
        ClampScroll(*s);
        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &pt);
        int hover = RowAtY(*s, (float)pt.y / s->scale);
        if (hover != s->hover) s->hover = hover;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN: {
        if (!s) break;
        switch (wp) {
        case VK_DOWN: s->hover = NextChoice(*s, s->hover < 0 ? -1 : s->hover, 1); break;
        case VK_UP: s->hover = NextChoice(*s, s->hover < 0 ? (int)s->rows->size() : s->hover, -1); break;
        case VK_HOME: s->hover = NextChoice(*s, -1, 1); break;
        case VK_END: s->hover = NextChoice(*s, (int)s->rows->size(), -1); break;
        case VK_PRIOR: s->scroll -= s->viewH * 0.9f; ClampScroll(*s); return 0;
        case VK_NEXT: s->scroll += s->viewH * 0.9f; ClampScroll(*s); return 0;
        case VK_RETURN:
            if (s->hover >= 0) { s->result = s->hover; s->done = true; }
            return 0;
        case VK_ESCAPE:
            s->done = true;
            return 0;
        case VK_TAB:
            s->done = true;
            return 0;
        default:
            return 0;
        }
        EnsureVisible(*s, s->hover);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_KILLFOCUS:
    case WM_CANCELMODE:
        if (s) s->done = true;
        return 0;
    case WM_ACTIVATE:
        if (s && LOWORD(wp) == WA_INACTIVE) s->done = true;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int ShowComboMenu(HWND owner, const RectF& anchor, const std::vector<ComboRow>& rows, float scale,
                  Font* labelFont, Font* hintFont, Font* headerFont, int selected) {
    if (rows.empty()) return -1;

    static bool registered = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_DROPSHADOW;
        wc.lpfnWndProc = MenuProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        if (!RegisterClassExW(&wc)) return -1;
        registered = true;
    }

    MenuState s;
    s.rows = &rows;
    s.labelFont = labelFont;
    s.hintFont = hintFont;
    s.headerFont = headerFont;
    s.scale = scale <= 0.0f ? 1.0f : scale;
    s.contentH = ContentHeight(rows);

    s.width = std::min(std::max(anchor.Width, 420.0f), 700.0f);

    // Placement and height are decided together: the panel hangs below the field, flips above it
    // when the screen ends there, and otherwise takes whatever room the better side offers and
    // scrolls. Sizing it from the list alone would cut off the last group on a short screen.
    POINT below{ (LONG)(anchor.X * s.scale),
                 (LONG)((anchor.Y + anchor.Height + kGap) * s.scale) };
    ClientToScreen(owner, &below);
    POINT above{ (LONG)(anchor.X * s.scale), (LONG)((anchor.Y - kGap) * s.scale) };
    ClientToScreen(owner, &above);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mi);

    const float want = std::min(s.contentH + kPadY * 2.0f, kMaxH);
    const float roomBelow = (float)(mi.rcWork.bottom - below.y) / s.scale;
    const float roomAbove = (float)(above.y - mi.rcWork.top) / s.scale;
    POINT pt = below;
    if (want > roomBelow && roomAbove > roomBelow) {
        s.height = std::max(std::min(want, roomAbove), kMinH);
        pt.y = above.y - (int)(s.height * s.scale + 0.5f);
        if (pt.y < mi.rcWork.top) pt.y = mi.rcWork.top;
    } else {
        s.height = std::max(std::min(want, roomBelow), kMinH);
    }
    s.viewH = s.height - kPadY * 2.0f;

    if (selected >= 0) {
        s.hover = selected;
        EnsureVisible(s, selected);
    }

    if (pt.x + (int)(s.width * s.scale) > mi.rcWork.right) {
        pt.x = mi.rcWork.right - (int)(s.width * s.scale);
    }

    const int physW = (int)(s.width * s.scale + 0.5f);
    const int physH = (int)(s.height * s.scale + 0.5f);
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"", WS_POPUP, pt.x, pt.y, physW, physH,
                                owner, nullptr, inst, &s);
    if (!hwnd) return -1;

    HRGN rgn = CreateRoundRectRgn(0, 0, physW + 1, physH + 1, (int)(kRadius * 2 * s.scale),
                                 (int)(kRadius * 2 * s.scale));
    SetWindowRgn(hwnd, rgn, TRUE); // the window owns the region now

    ShowWindow(hwnd, SW_SHOWNA);
    SetFocus(hwnd);
    // Capture the mouse for as long as the panel is open. Without it the click that dismisses the
    // panel would reach the builder window and, when it lands on the very arrow that opened the
    // panel, immediately open a second one.
    SetCapture(hwnd);
    UpdateWindow(hwnd);

    PumpUntil(&s.done);

    if (GetCapture() == hwnd) ReleaseCapture();
    DestroyWindow(hwnd);
    return s.result;
}

} // namespace ui
