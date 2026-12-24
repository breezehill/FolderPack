// FolderPack builder GUI.
// Win32 + GDI+ custom drawn interface: drag & drop or browse a folder, compress it into a
// self-extracting single EXE, configure the extraction folder and the program to launch.

#include "common.h"
#include "combo_menu.h"
#include "format.h"
#include "pack_core.h"
#include "preset.h"
#include "ui_util.h"
#include "version.h"

#include <ole2.h>
#include <shlobj.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <windowsx.h>
#include <atomic>
#include <cstring>
#include <vector>
#include <string>

using namespace fpk;
using namespace ui;

namespace {

constexpr int kW = 980;
// One fixed window height for every tab: all panels render into the same panel area
// (kPanelH below) and spread their rows to fill it, so switching tabs never resizes the window.
constexpr int kH = 686;

constexpr int ID_EDIT_OUTPUT = 102;
constexpr int ID_EDIT_TARGET = 103;
constexpr int ID_EDIT_RUN = 104;
constexpr int ID_EDIT_ARGS = 105;

// Compression segmented control: one virtual id per level.
constexpr int ID_SEG_FAST = 107;
constexpr int ID_SEG_STANDARD = 108;
constexpr int ID_SEG_MAX = 109;

// Appearance card: the two optional overrides for the package's own icon and VERSIONINFO.
constexpr int ID_EDIT_ICON = 110;
constexpr int ID_EDIT_VERSION = 111;
constexpr int ID_BTN_ICON = 112;
constexpr int ID_BTN_VERSION = 113;
// Optional English name, shown by the package when it runs on a system with an English UI.
constexpr int ID_EDIT_NAME_EN = 123;

// The little arrow inside the "extract to" field that opens the list of common destinations.
constexpr int ID_BTN_TARGET_MENU = 114;

// Architecture panel: one virtual id per segment, plus the second launcher a dual-arch package
// needs. Numbered away from the options range so the "is this an option?" test cannot swallow them.
constexpr int ID_SEG_ARCH_X64 = 160;
constexpr int ID_SEG_ARCH_X86 = 161;
constexpr int ID_SEG_ARCH_DUAL = 162;
constexpr int ID_EDIT_RUN64 = 163;
constexpr int ID_BTN_RUN64 = 164;

// The text fields are not numbered in one block (the segmented control and the two appearance
// buttons sit in between), so anything that has to act on "every field" asks this instead of
// comparing against a range. Keeping it in one place is what stops a field from being forgotten.
constexpr bool IsFieldId(int id) {
    return id == ID_EDIT_OUTPUT || id == ID_EDIT_TARGET || id == ID_EDIT_RUN ||
           id == ID_EDIT_ARGS || id == ID_EDIT_ICON || id == ID_EDIT_VERSION ||
           id == ID_EDIT_NAME_EN || id == ID_EDIT_RUN64;
}

// Extraction options: one virtual id per checkbox, in the order of kOptSpecs below.
constexpr int ID_OPT_FIRST = 115;

// The About card. Its ids sit above the options range so that the "is this an option?" test
// (`id >= ID_OPT_FIRST && id < ID_OPT_FIRST + kOptCount`) can never swallow one of them.
constexpr int ID_BTN_ABOUT = 130;
constexpr int ID_BTN_ABOUT_COPY = 131;
constexpr int ID_BTN_ABOUT_CLOSE = 132;

// The five panels folded behind the tab strip. Derived from kBuilderLastTab (preset.h) so the
// saved-tab clamp and the strip itself can never disagree about how many panels there are.
constexpr int ID_TAB_FIRST = 140;
constexpr int kTabCount = kBuilderLastTab + 1;

// Preset bar: selector (opens the list), save, delete.
constexpr int ID_BTN_SCHEME_MENU = 150;
constexpr int ID_BTN_SCHEME_SAVE = 151;
constexpr int ID_BTN_SCHEME_DELETE = 152;

// The brand logo in the top-left corner: hand cursor, opens the product page.
constexpr int ID_BTN_LOGO = 153;
constexpr wchar_t kLogoUrl[] = L"https://breezehill.github.io/";

constexpr UINT_PTR kTimerSave = 1;
constexpr UINT kSaveDelayMs = 700;

constexpr UINT WM_APP_PROGRESS = WM_APP + 1;
constexpr UINT WM_APP_DONE = WM_APP + 2;
constexpr UINT WM_APP_ENTER = WM_APP + 3;
constexpr UINT WM_APP_ESCAPE = WM_APP + 4;
constexpr UINT WM_APP_TARGET_MENU = WM_APP + 5;
constexpr UINT WM_APP_SCHEME_MENU = WM_APP + 6;

enum class BtnKind { Primary, Secondary };
enum class BtnIcon { None, Play, FolderOpen, Close, Refresh };

struct Btn {
    int id = 0;
    std::wstring text;
    BtnKind kind = BtnKind::Secondary;
    BtnIcon icon = BtnIcon::None;
    RectF rect;
};

struct ProgressMsg {
    int permille = 0;
    int filesDone = 0;
    int filesTotal = 0;
    uint64_t rawDone = 0;
    uint64_t rawTotal = 0;
    std::wstring current;
};

struct DoneMsg { PackResult result; };

struct Fonts {
    Font* brand = nullptr;
    Font* brandSub = nullptr;
    Font* pill = nullptr;
    Font* cardTitle = nullptr;
    Font* badge = nullptr;
    Font* body = nullptr;
    Font* bodyBold = nullptr;
    Font* small = nullptr;
    Font* tiny = nullptr;
    Font* field = nullptr;
    Font* button = nullptr;
    Font* primary = nullptr;
    Font* footerTitle = nullptr;
    ~Fonts() { Reset(); }
    void Reset() {
        delete brand; delete brandSub; delete pill; delete cardTitle; delete badge;
        delete body; delete bodyBold; delete small; delete tiny; delete field;
        delete button; delete primary; delete footerTitle;
        brand = brandSub = pill = cardTitle = badge = body = bodyBold = small = tiny = field = button = primary = footerTitle = nullptr;
    }
    void Create(UiLang lang) {
        Reset();
        brand = MakeFont(lang, 24.0f, true);
        brandSub = MakeFont(lang, 12.0f, false);
        pill = MakeFont(lang, 10.5f, true);
        cardTitle = MakeFont(lang, 15.0f, true);
        badge = MakeFont(lang, 10.0f, true);
        body = MakeFont(lang, 12.5f, false);
        bodyBold = MakeFont(lang, 13.0f, true);
        small = MakeFont(lang, 11.5f, false);
        tiny = MakeFont(lang, 10.5f, false);
        field = MakeFont(lang, 13.0f, false);
        button = MakeFont(lang, 13.0f, true);
        primary = MakeFont(lang, 13.5f, true);
        footerTitle = MakeFont(lang, 12.5f, true);
    }
};

struct EditCtx {
    HWND hwnd = nullptr;
    WNDPROC oldProc = nullptr;
    int id = 0;
    std::wstring placeholder;
};

enum class State { Idle, Building, Done };

// What the package does while it extracts. Every field is one bit of ConfigHead::flags and is acted
// on by the stub on the target machine, so ticking a box here changes nothing about the archive
// itself — only how it behaves when someone opens it.
//
// Elevation is on out of the box: a package that writes into Program Files, registers a service or
// drops files next to another program's install needs it, and the failure mode without it is a
// half-finished extraction in a redirected folder that the user has to clean up by hand. The rest
// stay off, which is the plain "unpack it and run it" package FolderPack has always produced.
struct OptFlags {
    bool request_admin = true;     // ask for elevation via the SFX's own manifest
    bool silent = false;           // no progress window unless something fails
    bool overwrite = true;         // replace files that are already at the target
    bool delete_after_run = false; // remove what we extracted once the program exits
    bool desktop_shortcut = false;
    bool start_menu_shortcut = false;
    bool hide_dir = false;
    bool hide_files = false;
};

// One box in the options card. `needs_run` marks the three that are pointless without a program to
// launch, so they stay greyed out until one is chosen instead of silently doing nothing.
struct OptSpec {
    const wchar_t* zh;
    const wchar_t* en;
    bool needs_run;
};

constexpr int kOptCount = 8;

// Two rows of four, read left to right: the first row is about how the package runs, the second
// about what it leaves behind. Keeping that order matters more than any ranking of the boxes.
const OptSpec kOptSpecs[kOptCount] = {
    { L"请求管理员权限", L"Request admin rights", false },
    { L"静默释放（无进度窗）", L"Silent (no window)", false },
    { L"覆盖已有文件", L"Overwrite existing files", false },
    { L"删除释放的文件", L"Delete extracted files", true },
    { L"桌面快捷方式", L"Desktop shortcut", true },
    { L"开始菜单快捷方式", L"Start menu shortcut", true },
    { L"隐藏释放目录", L"Hide extraction folder", false },
    { L"隐藏释放文件", L"Hide extracted files", false },
};

struct BuilderApp {
    HWND hwnd = nullptr;
    UiLang lang = UiLang::En;
    float scale = 1.0f;
    Fonts fonts;

    // The extractor for 64-bit packages, and the same extractor built for 32-bit Windows. Which one
    // a package gets is the only thing that decides which Windows can open it, so both travel inside
    // FolderPack.exe (resources 101 and 103) and neither is ever loaded from disk.
    std::vector<uint8_t> stub;
    std::vector<uint8_t> stub32;
    std::wstring stubError;

    // Source
    std::wstring sourceDir;
    FolderStats stats;
    bool sourceValid = false;

    Compression level = Compression::Standard;

    // Which build of the extractor the package gets. The program 64-bit Windows runs lives in
    // edits[7], next to the other launcher fields, because that is what the user types into.
    Arch arch = Arch::X64;

    // Edit controls
    EditCtx edits[8];
    HFONT editFont = nullptr;
    HBRUSH whiteBrush = nullptr;
    HBRUSH disabledBrush = nullptr;
    bool suppressChange = false;
    bool outputAuto = true;
    bool runAuto = true;
    bool runChecked = false;

    // The eight extraction switches from the options card. They are applied in StartBuild and mean
    // nothing before that, so they survive a rebuild untouched.
    OptFlags opts;

    // Extract-to field: `targetAuto` means the text came from the drop-down, and `targetBase` is
    // the container it was built from ("%LOCALAPPDATA%", "C:\", ...). While that holds, changing the
    // source folder rewrites the folder name at the end so the two never disagree.
    bool targetAuto = false;
    std::wstring targetBase;
    bool menuOpen = false;

    // Which panel the tab strip shows. The window height follows it, and the fields belonging to
    // the other panels are hidden rather than left floating over the wrong card.
    int activeTab = 1;
    float winH = 0.0f;              // logical height of the window (fixed, kH)

    // Named parameter sets from presets.ini. `currentScheme` empty means the window holds unsaved
    // settings; `schemeSnapshot` is the serialized state at the last load/save and is what tells
    // the preset bar whether the user has changed something since.
    std::vector<Preset> presets;
    std::wstring currentScheme;
    std::wstring schemeSnapshot;
    // Read in wWinMain before the window exists so it opens at the right height, applied in WM_CREATE.
    BuilderSettings startupState;
    bool hasStartupState = false;

    State state = State::Idle;
    std::wstring statusTitle;
    std::wstring statusSub;
    Color statusColor = kAccent;

    // Building
    PackOptions job;
    HANDLE thread = nullptr;
    std::atomic<bool> cancel{ false };
    bool cancelRequested = false;
    bool closeWhenDone = false;
    uint64_t lastPostTick = 0;
    int permille = 0;
    int filesDone = 0;
    int filesTotal = 0;
    uint64_t rawDone = 0;
    uint64_t rawTotal = 0;
    std::wstring currentFile;

    PackResult lastResult;
    std::wstring lastBuiltOutput;

    // Interaction
    std::vector<Btn> buttons;
    // The About card is painted as a scrim over the whole window instead of being a dialog. Its two
    // buttons live in their own list because they are only hit-testable while it is open, and the
    // six edit controls have to be hidden for the duration: child windows always paint after the
    // parent, so they would otherwise float on top of the scrim.
    bool aboutOpen = false;
    // Sticky for the lifetime of the card: the copy button relabels itself instead of raising a
    // toast, and there is nowhere to put a timer without adding one to the message loop.
    bool aboutCopied = false;
    std::vector<Btn> aboutButtons;
    int hoverBtn = 0;
    int pressedBtn = 0;
    bool mouseTracked = false;
    bool dragOver = false;
    IDropTarget* dropTarget = nullptr;

    BackBuffer bb;
};

BuilderApp* g_app = nullptr;

const wchar_t* T(const wchar_t* zh, const wchar_t* en) {
    return g_app && g_app->lang == UiLang::En ? en : zh;
}

// Single mapping from box index to the flag it edits. Kept next to kOptSpecs so the two lists can
// be read against each other, and used by drawing, hit testing and StartBuild alike.
bool& OptFlag(BuilderApp& app, int i) {
    switch (i) {
    case 0: return app.opts.request_admin;
    case 1: return app.opts.silent;
    case 2: return app.opts.overwrite;
    case 3: return app.opts.delete_after_run;
    case 4: return app.opts.desktop_shortcut;
    case 5: return app.opts.start_menu_shortcut;
    case 6: return app.opts.hide_dir;
    default: return app.opts.hide_files;
    }
}

// A box is blocked when ticking it would produce a package that lies about what it does: the three
// launcher options mean nothing without a program to launch, and a shortcut is pointless when the
// file it points at is deleted the moment that program exits. Blocked boxes are drawn grey, do not
// respond to clicks and never reach the packer.
bool OptBlocked(const BuilderApp& app, int i) {
    if (kOptSpecs[i].needs_run && !app.runChecked) return true;
    const bool is_shortcut = (i == 4 || i == 5);
    return is_shortcut && app.opts.delete_after_run;
}

// ---------------------------------------------------------------------------
// Layout
// ---------------------------------------------------------------------------

// Vertical rhythm of the window, in logical pixels. Card 1 (source + output) stays on screen for
// every tab because it is the required part; the rest is folded into five panels behind the tab
// strip, so the window only has to be as tall as the panel currently open.
constexpr float kHeaderH = 92.0f;
constexpr float kSchemeY = 100.0f;
constexpr float kSchemeH = 48.0f;
constexpr float kCard1Y = 156.0f;
constexpr float kCard1H = 176.0f;
constexpr float kTabY = 340.0f;
constexpr float kTabH = 44.0f;
constexpr float kPanelY = 392.0f;
constexpr float kFooterGap = 12.0f;
constexpr float kFooterH = 66.0f;

// Height of every panel's card. Each tab spreads its rows across this area (the spacing is kept
// next to the paint code that fills it), so the window keeps one fixed height however the tabs
// are switched.
constexpr float kPanelH = 216.0f;

struct Layout {
    RectF schemeCard, schemeField, btnSchemeSave, btnSchemeDelete;
    // Card 1 carries the output row as well, so there is no separate card2: "what goes in" and
    // "what comes out" belong together.
    RectF card1, zone, fieldOutput, btnOutput;
    RectF tabStrip, tabs[kTabCount], panel;
    // Compression panel
    RectF seg, segDesc, compNote;
    // Extraction & launch panel
    RectF fieldTarget, btnTarget, btnTargetMenu, fieldRun, btnRun, fieldArgs;
    RectF chkBox, chkHit;
    // Appearance panel
    RectF fieldIcon, btnIcon, fieldVersion, btnVersion, fieldNameEn;
    // Architecture panel
    RectF segArch, archDesc, archNote, fieldRun64, btnRun64;
    RectF footer;
    // The version pill doubles as the About button, so its rectangle is part of the layout rather
    // than a local in the paint code.
    RectF pill;
    float headerH = kHeaderH;
    float footerY = 0.0f;
    float totalH = 0.0f;
};

// Options grid: four across, two down, filling the panel's inner width exactly. The two rows are
// spread wide apart so the grid breathes inside the fixed panel height.
RectF OptBoxAt(const Layout& l, int i) {
    const float colW = (936.0f - 44.0f) / 4.0f;
    return RectF(44.0f + colW * (float)(i % 4), l.panel.Y + (i >= 4 ? 120.0f : 56.0f), 18.0f, 18.0f);
}

// The clickable area is taller than the box and reaches a little to the left, so the label counts as
// part of the target. Rows are 60 apart, which leaves the two hit bands with daylight between them.
RectF OptHitAt(const Layout& l, int i) {
    const float colW = (936.0f - 44.0f) / 4.0f;
    return RectF(44.0f + colW * (float)(i % 4) - 4.0f, l.panel.Y + (i >= 4 ? 114.0f : 50.0f), colW - 6.0f, 30.0f);
}

Layout GetLayout(int tab) {
    if (tab < 0 || tab >= kTabCount) tab = 0;
    Layout l;
    const float margin = 26.0f;
    const float cardW = kW - margin * 2;
    const float innerL = margin + 18.0f;        // 44
    const float innerR = margin + cardW - 18.0f; // 936

    // Preset bar: label + selector field + save + delete, on one slim card.
    l.schemeCard = RectF(margin, kSchemeY, cardW, kSchemeH);
    l.btnSchemeDelete = RectF(innerR - 72.0f, kSchemeY + 8.0f, 72.0f, 32.0f);
    l.btnSchemeSave = RectF(l.btnSchemeDelete.X - 8.0f - 108.0f, kSchemeY + 8.0f, 108.0f, 32.0f);
    l.schemeField = RectF(132.0f, kSchemeY + 8.0f, l.btnSchemeSave.X - 10.0f - 132.0f, 32.0f);

    l.card1 = RectF(margin, kCard1Y, cardW, kCard1H);
    l.zone = RectF(innerL, kCard1Y + 44.0f, cardW - 36.0f, 76.0f);
    l.fieldOutput = RectF(132.0f, kCard1Y + 130.0f, innerR - 132.0f - 118.0f, 36.0f);
    l.btnOutput = RectF(innerR - 108.0f, kCard1Y + 130.0f, 108.0f, 36.0f);

    l.tabStrip = RectF(margin, kTabY, cardW, kTabH);
    const float cellW = (cardW - 8.0f) / (float)kTabCount;
    for (int i = 0; i < kTabCount; ++i) {
        l.tabs[i] = RectF(l.tabStrip.X + 4.0f + cellW * (float)i, l.tabStrip.Y + 4.0f, cellW, kTabH - 8.0f);
    }

    // The panel's own top edge is where every panel-relative offset below starts.
    const float py = kPanelY;
    l.panel = RectF(margin, py, cardW, kPanelH);

    // Compression
    l.seg = RectF(innerL, py + 18.0f, 348.0f, 32.0f);
    l.segDesc = RectF(innerL + 364.0f, py + 17.0f, innerR - innerL - 364.0f, 34.0f);
    l.compNote = RectF(innerL, py + 62.0f, innerR - innerL, 18.0f);

    // Extraction & launch
    l.fieldTarget = RectF(132.0f, py + 16.0f, innerR - 132.0f - 110.0f, 36.0f);
    l.btnTargetMenu = RectF(l.fieldTarget.X + l.fieldTarget.Width - 30.0f, l.fieldTarget.Y, 30.0f, l.fieldTarget.Height);
    l.btnTarget = RectF(innerR - 100.0f, py + 16.0f, 100.0f, 36.0f);
    l.chkBox = RectF(44.0f, py + 90.0f, 20.0f, 20.0f);
    l.chkHit = RectF(44.0f, py + 84.0f, 360.0f, 32.0f);
    // Rows 1 and 3 share one field column (132 .. innerR-110) and one 100px button column
    // (innerR-100 .. innerR), so the three rows read as a grid instead of three separate lines.
    // The arguments row has no button, so its field runs on to the card's inner edge - the one
    // place where a wider field is right, because there is nothing to its right to line up with.
    l.fieldRun = RectF(132.0f, py + 122.0f, innerR - 132.0f - 110.0f, 36.0f);
    l.btnRun = RectF(innerR - 100.0f, py + 122.0f, 100.0f, 36.0f);
    l.fieldArgs = RectF(132.0f, py + 164.0f, innerR - 132.0f, 36.0f);

    // Appearance: icon, version info, English name. Rows are spread across the fixed panel height.
    l.fieldIcon = RectF(132.0f, py + 22.0f, innerR - 132.0f - 104.0f, 36.0f);
    l.btnIcon = RectF(innerR - 94.0f, py + 22.0f, 94.0f, 36.0f);
    l.fieldVersion = RectF(132.0f, py + 76.0f, innerR - 132.0f - 104.0f, 36.0f);
    l.btnVersion = RectF(innerR - 94.0f, py + 76.0f, 94.0f, 36.0f);
    // No picker button for this one, so the field runs to the card's inner edge.
    l.fieldNameEn = RectF(132.0f, py + 130.0f, innerR - 132.0f, 36.0f);

    // Architecture: the three-way switch on the first row, what it means on its own line below it
    // (the three answers each need a sentence, so it cannot share the row), then the 64-bit
    // launcher. The switch sits in the same field column as every other row, so the tabs read as
    // one grid even though their first rows differ.
    l.segArch = RectF(132.0f, py + 18.0f, 348.0f, 32.0f);
    l.archDesc = RectF(innerL, py + 58.0f, innerR - innerL, 20.0f);
    l.fieldRun64 = RectF(132.0f, py + 96.0f, innerR - 132.0f - 110.0f, 36.0f);
    l.btnRun64 = RectF(innerR - 100.0f, py + 96.0f, 100.0f, 36.0f);
    l.archNote = RectF(innerL, py + 140.0f, innerR - innerL, 20.0f);

    l.footerY = py + kPanelH + kFooterGap;
    l.totalH = l.footerY + kFooterH;
    l.footer = RectF(0.0f, l.footerY, (float)kW, kFooterH);
    l.pill = RectF((float)kW - 26.0f - 122.0f, 32.0f, 122.0f, 28.0f);
    return l;
}

Layout GetLayout(const BuilderApp& app) { return GetLayout(app.activeTab); }


// ---------------------------------------------------------------------------
// Edit helpers
// ---------------------------------------------------------------------------

std::wstring GetEditText(HWND hwnd) {
    if (!hwnd) return L"";
    int len = GetWindowTextLengthW(hwnd);
    std::wstring s((size_t)len + 1, L'\0');
    int n = GetWindowTextW(hwnd, &s[0], len + 1);
    s.resize(n > 0 ? (size_t)n : 0);
    return s;
}

void SetEditText(BuilderApp& app, int id, const std::wstring& text) {
    HWND h = GetDlgItem(app.hwnd, id);
    if (!h) return;
    bool old = app.suppressChange;
    app.suppressChange = true;
    SetWindowTextW(h, text.c_str());
    app.suppressChange = old;
    InvalidateRect(h, nullptr, TRUE);
}

void PlaceEdit(BuilderApp& app, EditCtx& e, const RectF& field, const std::wstring& placeholder,
               float rightInset = 0.0f) {
    if (!e.hwnd) return;
    e.placeholder = placeholder;
    float s = app.scale;
    int x = (int)((field.X + 12.0f) * s + 0.5f);
    int y = (int)((field.Y + (field.Height - 24.0f) / 2.0f) * s + 0.5f);
    int w = (int)((field.Width - 24.0f - rightInset) * s + 0.5f);
    int h = (int)(24.0f * s + 0.5f);
    MoveWindow(e.hwnd, x, y, w, h, TRUE);
}

LRESULT CALLBACK EditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    EditCtx* c = (EditCtx*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!c || !c->oldProc) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_PAINT: {
        LRESULT r = CallWindowProcW(c->oldProc, hwnd, msg, wp, lp);
        if (GetWindowTextLengthW(hwnd) == 0 && GetFocus() != hwnd && !c->placeholder.empty()) {
            HDC dc = GetDC(hwnd);
            if (dc) {
                HFONT oldF = (HFONT)SelectObject(dc, (HFONT)SendMessageW(hwnd, WM_GETFONT, 0, 0));
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, IsWindowEnabled(hwnd) ? RGB(152, 162, 179) : RGB(184, 193, 207));
                RECT rc;
                GetClientRect(hwnd, &rc);
                rc.left += 1;
                DrawTextW(dc, c->placeholder.c_str(), -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
                SelectObject(dc, oldF);
                ReleaseDC(hwnd, dc);
            }
        }
        return r;
    }
    case WM_SETFOCUS: {
        LRESULT r = CallWindowProcW(c->oldProc, hwnd, msg, wp, lp);
        PostMessageW(hwnd, EM_SETSEL, 0, -1);
        InvalidateRect(hwnd, nullptr, TRUE);
        return r;
    }
    case WM_KILLFOCUS: {
        LRESULT r = CallWindowProcW(c->oldProc, hwnd, msg, wp, lp);
        InvalidateRect(hwnd, nullptr, TRUE);
        return r;
    }
    case WM_KEYDOWN:
        if (wp == VK_RETURN) {
            PostMessageW(GetParent(hwnd), WM_APP_ENTER, c->id, 0);
            return 0;
        }
        if (wp == VK_ESCAPE) {
            PostMessageW(GetParent(hwnd), WM_APP_ESCAPE, 0, 0);
            return 0;
        }
        // Down / Alt+Down opens the destination list, the shortcut people expect from a combo box.
        if ((wp == VK_DOWN || wp == VK_F4) && c->id == ID_EDIT_TARGET) {
            PostMessageW(GetParent(hwnd), WM_APP_TARGET_MENU, 0, 0);
            return 0;
        }
        break;
    case WM_CHAR:
        if (wp == L'\r' || wp == L'\n') return 0;
        break;
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)c->oldProc);
        c->oldProc = nullptr;
        c->hwnd = nullptr;
        break;
    }
    return CallWindowProcW(c->oldProc, hwnd, msg, wp, lp);
}

void AttachEdit(BuilderApp& app, EditCtx& e, int id, const std::wstring& placeholder) {
    e.id = id;
    e.hwnd = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                             0, 0, 10, 10, app.hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    e.placeholder = placeholder;
    SetWindowLongPtrW(e.hwnd, GWLP_USERDATA, (LONG_PTR)&e);
    e.oldProc = (WNDPROC)SetWindowLongPtrW(e.hwnd, GWLP_WNDPROC, (LONG_PTR)EditProc);
    SendMessageW(e.hwnd, WM_SETFONT, (WPARAM)app.editFont, TRUE);
    SendMessageW(e.hwnd, EM_SETLIMITTEXT, 4096, 0);
    SendMessageW(e.hwnd, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(0, 0));
}

void UpdateEditFonts(BuilderApp& app) {
    if (app.editFont) DeleteObject(app.editFont);
    app.editFont = MakeEditFont(app.lang, 13.0f, app.scale);
    for (auto& e : app.edits) {
        if (e.hwnd) {
            SendMessageW(e.hwnd, WM_SETFONT, (WPARAM)app.editFont, TRUE);
            InvalidateRect(e.hwnd, nullptr, TRUE);
        }
    }
}

void LayoutEdits(BuilderApp& app) {
    Layout l = GetLayout(app);
    PlaceEdit(app, app.edits[0], l.fieldOutput, app.edits[0].placeholder);
    PlaceEdit(app, app.edits[1], l.fieldTarget, app.edits[1].placeholder, 30.0f);
    PlaceEdit(app, app.edits[2], l.fieldRun, app.edits[2].placeholder);
    PlaceEdit(app, app.edits[3], l.fieldArgs, app.edits[3].placeholder);
    PlaceEdit(app, app.edits[4], l.fieldIcon, app.edits[4].placeholder);
    PlaceEdit(app, app.edits[5], l.fieldVersion, app.edits[5].placeholder);
    PlaceEdit(app, app.edits[6], l.fieldNameEn, app.edits[6].placeholder);
    PlaceEdit(app, app.edits[7], l.fieldRun64, app.edits[7].placeholder);
}

// Which tab a field belongs to, or -1 for the output field in card 1 which is always on screen.
int TabOfEdit(int index) {
    switch (index) {
    case 0: return -1;
    case 1: case 2: case 3: return 1;  // extraction & launch
    case 4: case 5: case 6: return 3;  // appearance
    case 7: return 4;                  // architecture
    default: return -1;
    }
}

// Child windows paint on top of everything the parent draws, so a field that belongs to another
// panel has to be hidden when the tab changes (and while the About card covers the window).
void UpdateVisibleEdits(BuilderApp& app) {
    for (int i = 0; i < 8; ++i) {
        EditCtx& e = app.edits[i];
        if (!e.hwnd) continue;
        const int owner = TabOfEdit(i);
        const bool show = !app.aboutOpen && (owner < 0 || owner == app.activeTab);
        ShowWindow(e.hwnd, show ? SW_SHOWNA : SW_HIDE);
    }
    // Focus must not stay on a field that just went away: a hidden window still swallows the
    // keyboard, and Esc / Enter would stop reaching the frame.
    HWND f = GetFocus();
    for (auto& e : app.edits) {
        if (e.hwnd && e.hwnd == f && !IsWindowVisible(e.hwnd)) { SetFocus(app.hwnd); break; }
    }
}

void EnableEdit(BuilderApp& app, int id, bool enable) {
    HWND h = GetDlgItem(app.hwnd, id);
    if (h && (IsWindowEnabled(h) != FALSE) != enable) {
        EnableWindow(h, enable ? TRUE : FALSE);
        InvalidateRect(h, nullptr, TRUE);
    }
}

void SetControlsEnabled(BuilderApp& app, bool enable) {
    EnableEdit(app, ID_EDIT_OUTPUT, enable);
    EnableEdit(app, ID_EDIT_TARGET, enable);
    EnableEdit(app, ID_EDIT_RUN, enable && app.runChecked);
    EnableEdit(app, ID_EDIT_ARGS, enable && app.runChecked);
    EnableEdit(app, ID_EDIT_ICON, enable);
    EnableEdit(app, ID_EDIT_VERSION, enable);
    EnableEdit(app, ID_EDIT_NAME_EN, enable);
    EnableEdit(app, ID_EDIT_RUN64, enable && app.arch == Arch::Dual && app.runChecked);
}

// Defined with the rest of the persistence code; called from everywhere a setting changes so the
// state file catches up without the user having to do anything.
void ScheduleSave(BuilderApp& app);

// ---------------------------------------------------------------------------
// Status / buttons
// ---------------------------------------------------------------------------

void SetStatus(BuilderApp& app, const std::wstring& title, const std::wstring& sub, const Color& color) {
    app.statusTitle = title;
    app.statusSub = sub;
    app.statusColor = color;
}

void SetReadyStatus(BuilderApp& app) {
    SetStatus(app, T(L"准备就绪", L"Ready"),
              T(L"选择源文件夹，设置释放位置与启动程序，然后开始打包。",
                L"Choose a source folder, set the destination and launcher, then build."), kAccent);
}

void BuildButtons(BuilderApp& app);

void ResetDoneIfNeeded(BuilderApp& app) {
    if (app.state == State::Done) {
        app.state = State::Idle;
        SetReadyStatus(app);
        BuildButtons(app);
    }
}

void BuildButtons(BuilderApp& app) {
    app.buttons.clear();
    struct Spec { int id; std::wstring text; BtnKind kind; BtnIcon icon; float w; };
    std::vector<Spec> specs;
    if (app.state == State::Idle) {
        specs.push_back({ 2, T(L"退出", L"Exit"), BtnKind::Secondary, BtnIcon::None, 88.0f });
        specs.push_back({ 1, T(L"开始打包", L"Build package"), BtnKind::Primary, BtnIcon::Play, 152.0f });
    } else if (app.state == State::Building) {
        if (!app.cancelRequested) specs.push_back({ 3, T(L"取消打包", L"Cancel"), BtnKind::Secondary, BtnIcon::Close, 118.0f });
    } else if (app.state == State::Done) {
        specs.push_back({ 2, T(L"关闭", L"Close"), BtnKind::Secondary, BtnIcon::None, 88.0f });
        specs.push_back({ 4, T(L"打开所在文件夹", L"Open folder"), BtnKind::Secondary, BtnIcon::FolderOpen, 152.0f });
        // Rebuild exists because the common loop is "fix a file in the folder, pack again". Without
        // it the only way back was to touch some field, and nothing on screen said so.
        specs.push_back({ 6, T(L"重新打包", L"Rebuild"), BtnKind::Secondary, BtnIcon::Refresh, 124.0f });
        specs.push_back({ 5, T(L"运行单文件", L"Run package"), BtnKind::Primary, BtnIcon::Play, 132.0f });
    }
    const float gap = 10.0f;
    float total = 0.0f;
    for (auto& s : specs) total += s.w;
    if (!specs.empty()) total += gap * (specs.size() - 1);
    float x = (float)kW - 26.0f - total;
    const float footerY = GetLayout(app).footerY;
    float y = (app.state == State::Building) ? (footerY + 13.0f) : (footerY + 18.0f);
    float h = 40.0f;
    for (auto& s : specs) {
        Btn b;
        b.id = s.id; b.text = s.text; b.kind = s.kind; b.icon = s.icon;
        b.rect = RectF(x, y, s.w, h);
        app.buttons.push_back(b);
        x += s.w + gap;
    }
}

const Btn* FindBtn(const BuilderApp& app, float x, float y) {
    // While the About card is up it is the only thing with buttons, so the footer's do not need to
    // be excluded one by one - there is exactly one list in play.
    const std::vector<Btn>& list = app.aboutOpen ? app.aboutButtons : app.buttons;
    for (auto& b : list) {
        if (x >= b.rect.X && x <= b.rect.X + b.rect.Width && y >= b.rect.Y && y <= b.rect.Y + b.rect.Height) return &b;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// About card
// ---------------------------------------------------------------------------

// Derived from the pointer size rather than written down, so a 32-bit build cannot end up
// claiming to be 64-bit.
const wchar_t* BuildArch() { return sizeof(void*) == 8 ? L"64-bit" : L"32-bit"; }

RectF AboutCardRect(float winH) {
    // Wide enough for the facts on the left and the account QR code on the right. Centred in
    // whatever height the open tab gives the window; the tallest panel is the reference.
    const float w = 760.0f, h = 392.0f;
    return RectF(((float)kW - w) / 2.0f, (winH - h) / 2.0f - 10.0f, w, h);
}

// Where the QR code sits on the card: a white panel holding the picture, and a caption under it.
RectF AboutQrPanel(float winH) {
    const RectF card = AboutCardRect(winH);
    const float side = 176.0f;
    return RectF(card.X + card.Width - 26.0f - side, card.Y + 98.0f, side, side);
}

RectF AboutQrCaption(float winH) {
    const RectF p = AboutQrPanel(winH);
    return RectF(p.X, p.Y + p.Height + 12.0f, p.Width, 28.0f);
}

// The QR code is a PNG carried as RCDATA 102. Decoded once and kept for the life of the process:
// a stream-backed Bitmap would otherwise have to stay alive alongside it, and the About card is
// opened more than once.
Bitmap* LoadQrImage() {
    static Bitmap* cached = nullptr;
    if (cached) return cached;
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(102), RT_RCDATA);
    HGLOBAL hg = res ? LoadResource(nullptr, res) : nullptr;
    const BYTE* p = hg ? (const BYTE*)LockResource(hg) : nullptr;
    const DWORD size = res ? SizeofResource(nullptr, res) : 0;
    if (!p || size == 0) return nullptr;
    IStream* st = SHCreateMemStream(p, size);
    if (!st) return nullptr;
    cached = Bitmap::FromStream(st, FALSE);  // FALSE: the bitmap keeps its own copy of the pixels
    st->Release();
    if (cached && cached->GetLastStatus() != Ok) { delete cached; cached = nullptr; }
    return cached;
}

// The card is the one place that answers "which version is this, and what does it produce", which
// is what people are asked for when they report a problem. The keys stay in English on purpose:
// the text is pasted into a bug report, and a localized label would make two reports from the same
// build look different.
std::wstring AboutText() {
    std::wstring s;
    s += L"FolderPack " FPK_VERSION_W4 L"\n";
    s += L"Architecture: " + std::wstring(BuildArch()) + L"\n";
    s += L"Built: " + Utf8ToWide(std::string(__DATE__)) + L"\n";
    s += L"Archive format: FPK1 v" + FormatInt(kFormatVersion) + L"\n";
    s += L"Compression: LZMA (solid) / deflate (per file)\n";
    s += L"Requires: Windows 7 or later, x64\n";
    s += L"Copyright (C) 2026\n";
    s += L"WeChat official account: " + std::wstring(L"星火智运维") + L"\n";
    return s;
}

bool CopyToClipboard(HWND owner, const std::wstring& text) {
    if (!OpenClipboard(owner)) return false;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    bool ok = false;
    if (h) {
        if (void* p = GlobalLock(h)) {
            memcpy(p, text.c_str(), bytes);
            GlobalUnlock(h);
            // On success the clipboard owns the block; on failure it is still ours to free.
            ok = SetClipboardData(CF_UNICODETEXT, h) != nullptr;
        }
        if (!ok) GlobalFree(h);
    }
    CloseClipboard();
    return ok;
}

void BuildAboutButtons(BuilderApp& app) {
    app.aboutButtons.clear();
    const RectF card = AboutCardRect(app.winH);
    const float h = 38.0f, gap = 10.0f;
    const float y = card.Y + card.Height - 22.0f - h;
    // Widths are fixed so the row does not jump when the copy button changes its label.
    const float wCopy = app.lang == UiLang::Zh ? 124.0f : 152.0f;
    const float wClose = 92.0f;
    const float x = card.X + card.Width - 24.0f - wClose - gap - wCopy;

    Btn copy;
    copy.id = ID_BTN_ABOUT_COPY;
    copy.text = app.aboutCopied ? T(L"已复制", L"Copied") : T(L"复制版本信息", L"Copy version info");
    copy.kind = BtnKind::Secondary;
    copy.rect = RectF(x, y, wCopy, h);
    app.aboutButtons.push_back(copy);

    Btn close;
    close.id = ID_BTN_ABOUT_CLOSE;
    close.text = T(L"关闭", L"Close");
    close.kind = BtnKind::Primary;
    close.rect = RectF(x + wCopy + gap, y, wClose, h);
    app.aboutButtons.push_back(close);
}

void SetAboutOpen(BuilderApp& app, bool open) {
    if (app.aboutOpen == open) return;
    app.aboutOpen = open;
    if (open) {
        app.aboutCopied = false;
        BuildAboutButtons(app);
    } else {
        app.aboutButtons.clear();
    }
    // Hides every field while the card is up, and brings back only the ones the open tab owns.
    UpdateVisibleEdits(app);
    app.hoverBtn = 0;
    app.pressedBtn = 0;
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

// Returns the index of the compression segment under the point, or -1.
int SegIndexAt(const RectF& seg, float x, float y) {
    if (x < seg.X || x > seg.X + seg.Width || y < seg.Y || y > seg.Y + seg.Height) return -1;
    float segW = (seg.Width - 8.0f) / 3.0f;
    int i = (int)((x - seg.X - 4.0f) / segW);
    if (i < 0) i = 0;
    if (i > 2) i = 2;
    return i;
}

void SetLevel(BuilderApp& app, int index) {
    if (app.state == State::Building) return;
    ResetDoneIfNeeded(app);
    static const Compression kLevels[3] = { Compression::Fast, Compression::Standard, Compression::Maximum };
    if (index < 0 || index > 2) return;
    if (app.level == kLevels[index]) return;
    app.level = kLevels[index];
    ScheduleSave(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void SetArch(BuilderApp& app, int index) {
    if (app.state == State::Building) return;
    ResetDoneIfNeeded(app);
    static const Arch kArch[3] = { Arch::X64, Arch::X86, Arch::Dual };
    if (index < 0 || index > 2) return;
    if (app.arch == kArch[index]) return;
    app.arch = kArch[index];
    // The second launcher belongs to one of the three answers. Greying the field out for the other
    // two says so; hiding it would leave the user wondering where the program they typed went.
    EnableEdit(app, ID_EDIT_RUN64, app.arch == Arch::Dual && app.runChecked);
    ScheduleSave(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

// Single source of truth for "what did the user hit". Returns 0 for empty space, 101..106 for the
// custom-drawn widgets, ID_SEG_FAST.. for the compression segments, and button ids otherwise.
int HitTest(BuilderApp& app, float x, float y) {
    if (const Btn* b = FindBtn(app, x, y)) return b->id;
    // The scrim swallows everything else, including clicks on the widgets it covers: the fields are
    // hidden but the cards behind it are still painted, and a click that silently changed a setting
    // under an opaque panel would be the worst kind of surprise.
    if (app.aboutOpen) return 0;
    Layout l = GetLayout(app);
    auto in = [&](const RectF& r) { return x >= r.X && x <= r.X + r.Width && y >= r.Y && y <= r.Y + r.Height; };
    // The tab strip stays live while a build runs: the settings are read-only then, but looking at
    // another panel changes nothing and the footer keeps showing progress.
    for (int i = 0; i < kTabCount; ++i) {
        if (in(l.tabs[i])) return ID_TAB_FIRST + i;
    }
    // The logo is reachable even while a build runs — it only opens the product page.
    if (in(RectF(26.0f, 23.0f, 46.0f, 46.0f))) return ID_BTN_LOGO;
    if (app.state == State::Building) return 0;
    if (in(l.pill)) return ID_BTN_ABOUT;
    if (in(l.schemeField)) return ID_BTN_SCHEME_MENU;
    if (in(l.btnSchemeSave)) return ID_BTN_SCHEME_SAVE;
    if (in(l.btnSchemeDelete) && !app.currentScheme.empty()) return ID_BTN_SCHEME_DELETE;
    if (in(l.zone)) return 101;
    if (in(l.btnOutput)) return 102;
    switch (app.activeTab) {
    case 0: {
        int seg = SegIndexAt(l.seg, x, y);
        if (seg >= 0) return ID_SEG_FAST + seg;
        break;
    }
    case 1:
        if (in(l.btnTargetMenu)) return ID_BTN_TARGET_MENU;
        if (in(l.btnTarget)) return 103;
        if (in(l.btnRun) && app.runChecked) return 104;
        if (in(l.chkHit)) return 106;
        break;
    case 2:
        // Boxes that need a launcher are skipped entirely while there is none, so the pointer does
        // not turn into a hand over a switch that would refuse the click.
        for (int i = 0; i < kOptCount; ++i) {
            if (OptBlocked(app, i)) continue;
            if (in(OptHitAt(l, i))) return ID_OPT_FIRST + i;
        }
        break;
    case 3:
        if (in(l.btnIcon)) return ID_BTN_ICON;
        if (in(l.btnVersion)) return ID_BTN_VERSION;
        break;
    case 4: {
        int seg = SegIndexAt(l.segArch, x, y);
        if (seg >= 0) return ID_SEG_ARCH_X64 + seg;
        if (in(l.btnRun64) && app.runChecked && app.arch == Arch::Dual) return ID_BTN_RUN64;
        break;
    }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// "Extract to" drop-down
// ---------------------------------------------------------------------------

// The folder name that gets appended to whichever container the user picks. It follows the source
// folder, because that is what the package is called and where people expect it to land.
std::wstring FolderNameFor(const BuilderApp& app) {
    std::wstring name = BaseName(app.sourceDir);
    return name.empty() ? T(L"程序文件夹", L"AppFolder") : name;
}

std::wstring FreeSpaceOf(const std::wstring& path) {
    ULARGE_INTEGER avail{}, total{};
    if (!GetDiskFreeSpaceExW(path.c_str(), &avail, &total, nullptr)) return std::wstring();
    return FormatBytes(avail.QuadPart);
}

// note replaces the free-space figure with a caveat, for targets that are not a permanent home.
// Both the caveat and the "needs admin" case use the caution colour, because both are a warning
// about the choice rather than a fact about the disk.
void AddPresetRow(std::vector<ComboRow>& rows, const wchar_t* zh, const wchar_t* en,
                  const std::wstring& expr, const std::wstring& folder, bool needsAdmin,
                  const wchar_t* note = nullptr) {
    ComboRow r;
    r.label = T(zh, en);
    r.value = expr;
    r.hint = JoinPath(expr, folder);
    if (note) {
        r.meta = note;
        r.warn = true;
    } else if (needsAdmin) {
        // Writing under Program Files needs an elevated package; say so instead of pretending.
        r.meta = T(L"需要管理员", L"needs admin");
        r.warn = true;
    } else {
        std::wstring free = FreeSpaceOf(ExpandEnvironment(expr));
        if (!free.empty()) r.meta = FormatStr(T(L"可用 %s", L"%s free"), free.c_str());
    }
    rows.push_back(r);
}

void AddDriveRows(std::vector<ComboRow>& rows, const std::wstring& folder) {
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        const wchar_t letter = (wchar_t)(L'A' + i);
        const std::wstring root = std::wstring(1, letter) + L":\\";
        const UINT type = GetDriveTypeW(root.c_str());
        // Removable and optical drives are left out on purpose: a package is not something people
        // extract to a USB stick by default, and an empty card reader would just add noise.
        if (type != DRIVE_FIXED && type != DRIVE_REMOTE) continue;

        wchar_t label[MAX_PATH + 1] = {};
        GetVolumeInformationW(root.c_str(), label, MAX_PATH, nullptr, nullptr, nullptr, nullptr, 0);
        ULARGE_INTEGER avail{}, total{};
        GetDiskFreeSpaceExW(root.c_str(), &avail, &total, nullptr);

        ComboRow r;
        std::wstring name = label;
        if (name.empty()) name = (type == DRIVE_REMOTE) ? T(L"网络驱动器", L"Network drive") : T(L"本地磁盘", L"Local disk");
        r.label = FormatStr(L"%c:  %s", letter, name.c_str());
        r.hint = JoinPath(root, folder);
        r.value = root;
        r.meta = FormatStr(T(L"可用 %s", L"%s free"), FormatBytes(avail.QuadPart).c_str());
        rows.push_back(r);
    }
}

std::vector<ComboRow> BuildTargetRows(const BuilderApp& app) {
    std::vector<ComboRow> rows;
    const std::wstring folder = FolderNameFor(app);
    auto header = [&](const wchar_t* zh, const wchar_t* en) {
        ComboRow h;
        h.kind = ComboRow::Header;
        h.label = T(zh, en);
        rows.push_back(h);
    };

    header(L"常用位置", L"Common locations");
    AddPresetRow(rows, L"桌面", L"Desktop", L"%USERPROFILE%\\Desktop", folder, false);
    AddPresetRow(rows, L"下载", L"Downloads", L"%USERPROFILE%\\Downloads", folder, false);
    AddPresetRow(rows, L"文档", L"Documents", L"%USERPROFILE%\\Documents", folder, false);
    // OneDrive is the one variable from the usual "all environment variables" lists that adds a
    // real capability here — extracting into it puts the result in the cloud — and it only exists
    // on machines where OneDrive is set up, so it is offered conditionally. The rest of those lists
    // (%ALLUSERSPROFILE%, %MyDocuments%, %UserDesktop%, %SystemDrive%, %SystemRoot%, %windir%,
    // %CommonProgramFiles% ...) either repeat a row above or point at somewhere no one unpacks an
    // application to, and listing them would bury the useful entries.
    {
        const std::wstring od = ExpandEnvironment(L"%OneDrive%");
        if (!od.empty() && od[0] != L'%' && IsDirectory(od))
            AddPresetRow(rows, L"OneDrive", L"OneDrive", L"%OneDrive%", folder, false);
    }
    AddPresetRow(rows, L"本地应用数据", L"Local app data", L"%LOCALAPPDATA%", folder, false);
    AddPresetRow(rows, L"漫游应用数据", L"Roaming app data", L"%APPDATA%", folder, false);
    // %TEMP% earns a row for a different reason than the others: it is the one target people can
    // throw away afterwards, which suits single-file tools that are used once. The caveat belongs
    // in the row itself — Windows and cleanup utilities do delete its contents — so it is marked
    // as a caution instead of advertising free space like a permanent location would.
    AddPresetRow(rows, L"临时目录", L"Temporary files", L"%TEMP%", folder, false, T(L"用完可删", L"safe to delete"));
    // Both program directories are listed by name. The 64-bit one is written as %ProgramW6432%
    // because that variable always names the 64-bit directory, while %ProgramFiles% follows the
    // width of whichever process expands it — and the expansion happens later, inside the package.
    // On 32-bit Windows %ProgramW6432% does not exist, so fall back to %ProgramFiles% there.
    // The x86 variant is skipped when the folder is absent (32-bit Windows, stripped-down images).
    std::wstring pf64 = L"%ProgramW6432%";
    {
        const std::wstring probe = ExpandEnvironment(pf64);
        if (probe.empty() || probe[0] == L'%') pf64 = L"%ProgramFiles%";
    }
    AddPresetRow(rows, L"程序目录（64 位）", L"Program files (64-bit)", pf64, folder, true);
    {
        const std::wstring x86 = ExpandEnvironment(L"%ProgramFiles(x86)%");
        if (!x86.empty() && x86[0] != L'%' && IsDirectory(x86))
            AddPresetRow(rows, L"程序目录（32 位）", L"Program files (32-bit)",
                         L"%ProgramFiles(x86)%", folder, true);
    }
    AddPresetRow(rows, L"公共数据", L"Program data", L"%ProgramData%", folder, true);

    header(L"本机磁盘", L"This computer");
    AddDriveRows(rows, folder);

    header(L"便携", L"Portable");
    {
        ComboRow p;
        p.label = T(L"跟随单文件位置", L"Next to the package");
        p.hint = T(L"留空：释放到与单文件同名的文件夹", L"Empty: a folder named after the EXE");
        rows.push_back(p);
    }
    return rows;
}

void OpenTargetMenu(BuilderApp& app) {
    if (app.state == State::Building || app.menuOpen) return;
    const std::vector<ComboRow> rows = BuildTargetRows(app);
    if (rows.empty()) return;

    // Preselect the preset the field currently starts with, so the list opens on the row in use.
    // An empty field matches nothing: scrolling straight to the bottom would hide the whole first
    // group, and there is nothing highlighted to justify it.
    const std::wstring cur = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_TARGET)));
    int selected = -1;
    if (!cur.empty()) {
        // People type both separators; a hand-typed "C:/Games" should still light up the C: row.
        std::wstring norm = cur;
        for (wchar_t& c : norm) if (c == L'/') c = L'\\';
        for (size_t i = 0; i < rows.size() && selected < 0; ++i) {
            if (rows[i].kind != ComboRow::Choice || rows[i].value.empty()) continue;
            const std::wstring& v = rows[i].value;
            if (StartsWithI(norm, v) && (norm.size() == v.size() || norm[v.size()] == L'\\')) selected = (int)i;
        }
    }

    app.menuOpen = true;
    const int pick = ui::ShowComboMenu(app.hwnd, GetLayout(app).fieldTarget, rows, app.scale,
                                       app.fonts.body, app.fonts.small, app.fonts.badge, selected);
    app.menuOpen = false;
    if (pick < 0) return;

    ResetDoneIfNeeded(app);
    const std::wstring base = rows[pick].value;
    app.targetAuto = true;
    app.targetBase = base;
    SetEditText(app, ID_EDIT_TARGET, base.empty() ? std::wstring() : JoinPath(base, FolderNameFor(app)));
    // Hand the caret back to the field: the folder name at the end is usually the part people tweak.
    if (HWND e = GetDlgItem(app.hwnd, ID_EDIT_TARGET)) SetFocus(e);
    ScheduleSave(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

// ---------------------------------------------------------------------------
// Source selection & related actions
// ---------------------------------------------------------------------------

std::wstring DefaultOutputFor(const std::wstring& sourceDir, UiLang lang) {
    std::wstring name = BaseName(sourceDir);
    if (name.empty()) name = L"Package";
    return JoinPath(DirName(sourceDir), name + (lang == UiLang::Zh ? L"_单文件.exe" : L"_Setup.exe"));
}

void UpdateSourceStatus(BuilderApp& app) {
    std::wstring sub;
    if (app.stats.files == 0) {
        sub = T(L"空文件夹：没有可打包的文件。", L"Empty folder: there are no files to package.");
        SetStatus(app, T(L"已选择源文件夹", L"Source folder selected"), sub, kDanger);
        return;
    }
    if (app.lang == UiLang::Zh) {
        sub = FormatStr(L"%d 个文件 · %d 个文件夹 · %s", app.stats.files, app.stats.dirs, FormatBytes(app.stats.bytes).c_str());
        if (app.stats.skipped > 0) sub += FormatStr(L" · 已跳过 %d 个符号链接", app.stats.skipped);
        if (app.stats.junk > 0) sub += FormatStr(L" · 已排除 %d 个系统文件", app.stats.junk);
    } else {
        sub = FormatStr(L"%d files · %d folders · %s", app.stats.files, app.stats.dirs, FormatBytes(app.stats.bytes).c_str());
        if (app.stats.skipped > 0) sub += FormatStr(L" · %d symlinks skipped", app.stats.skipped);
        if (app.stats.junk > 0) sub += FormatStr(L" · %d system files excluded", app.stats.junk);
    }
    SetStatus(app, T(L"已选择源文件夹", L"Source folder selected"), sub, kAccent);
}

void SelectSource(BuilderApp& app, const std::wstring& rawPath) {
    if (app.state == State::Building) return;
    ResetDoneIfNeeded(app);
    std::wstring path = NormalizePath(Trim(rawPath));
    if (path.empty() || !IsDirectory(path)) {
        SetStatus(app, T(L"无法导入", L"Import failed"),
                  T(L"请拖入或选择一个文件夹（不是文件）。", L"Please drop or choose a folder (not a file)."), kDanger);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }
    FolderStats st;
    std::wstring err;
    if (!ScanFolder(path, st, err)) {
        SetStatus(app, T(L"无法读取文件夹", L"Cannot read folder"), err, kDanger);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }
    app.sourceDir = path;
    app.stats = st;
    app.sourceValid = true;
    app.dragOver = false;

    std::wstring out = GetEditText(GetDlgItem(app.hwnd, ID_EDIT_OUTPUT));
    if (out.empty() || app.outputAuto) {
        app.outputAuto = true;
        SetEditText(app, ID_EDIT_OUTPUT, DefaultOutputFor(path, app.lang));
    }

    // A destination picked from the list ends in the folder name; keep that name in step with the
    // source folder so "%LOCALAPPDATA%\MyApp" never drifts to a stale app name.
    if (app.targetAuto) {
        SetEditText(app, ID_EDIT_TARGET,
                    app.targetBase.empty() ? std::wstring() : JoinPath(app.targetBase, BaseName(path)));
    }

    std::wstring run = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_RUN)));
    if (run.empty() || app.runAuto) {
        if (!st.suggested_exe.empty()) {
            app.runAuto = true;
            app.runChecked = true;
            SetEditText(app, ID_EDIT_RUN, st.suggested_exe);
        } else {
            app.runAuto = true;
            app.runChecked = false;
            SetEditText(app, ID_EDIT_RUN, L"");
        }
    }
    EnableEdit(app, ID_EDIT_RUN, app.runChecked);
    EnableEdit(app, ID_EDIT_ARGS, app.runChecked);
    UpdateSourceStatus(app);
    ScheduleSave(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void BrowseSource(BuilderApp& app) {
    std::wstring initial = app.sourceDir.empty() ? DirName(GetExePath()) : app.sourceDir;
    std::wstring dir = PickFolder(app.hwnd, T(L"选择要打包的源文件夹", L"Choose the source folder to package"), initial);
    if (!dir.empty()) SelectSource(app, dir);
}

void BrowseOutput(BuilderApp& app) {
    ResetDoneIfNeeded(app);
    std::wstring cur = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_OUTPUT)));
    std::wstring initialDir = cur.empty() ? (app.sourceDir.empty() ? GetExeDirectory() : DirName(app.sourceDir)) : DirName(cur);
    std::wstring defaultName = cur.empty() ? (app.sourceDir.empty() ? L"Package.exe" : BaseName(DefaultOutputFor(app.sourceDir, app.lang))) : BaseName(cur);
    std::wstring file = PickSaveExe(app.hwnd, T(L"保存单文件到", L"Save the single-file package as"), initialDir, defaultName);
    if (!file.empty()) {
        app.outputAuto = false;
        SetEditText(app, ID_EDIT_OUTPUT, file);
        ScheduleSave(app);
        InvalidateRect(app.hwnd, nullptr, FALSE);
    }
}

void BrowseTarget(BuilderApp& app) {
    ResetDoneIfNeeded(app);
    std::wstring cur = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_TARGET)));
    std::wstring initial;
    if (!cur.empty() && cur.find(L'%') == std::wstring::npos) initial = cur;
    else if (!app.sourceDir.empty()) initial = app.sourceDir;
    else initial = DirName(GetExePath());
    std::wstring dir = PickFolder(app.hwnd, T(L"选择默认释放到的文件夹", L"Choose the default extraction folder"), initial);
    if (!dir.empty()) {
        // A hand-picked folder is an exact path, not a container: stop tracking the list presets.
        app.targetAuto = false;
        app.targetBase.clear();
        SetEditText(app, ID_EDIT_TARGET, dir);
        ScheduleSave(app);
        InvalidateRect(app.hwnd, nullptr, FALSE);
    }
}

// Picks a program that has to live inside the source folder - that is the only place a package can
// take a file from - and writes its folder-relative path into field `id`. Shared by both launcher
// fields, which differ only in the dialog title. Returns false when nothing was written, so the
// caller can leave its own state alone on a cancel.
bool BrowseLauncherInto(BuilderApp& app, int id, const wchar_t* titleZh, const wchar_t* titleEn) {
    ResetDoneIfNeeded(app);
    if (app.sourceDir.empty() || !IsDirectory(app.sourceDir)) {
        SetStatus(app, T(L"请先选择源文件夹", L"Choose a source folder first"),
                  T(L"要运行的程序必须位于源文件夹内。", L"The program to launch must be inside the source folder."), kDanger);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return false;
    }
    std::wstring initialDir = app.sourceDir;
    std::wstring cur = Trim(GetEditText(GetDlgItem(app.hwnd, id)));
    if (!cur.empty()) {
        std::wstring full = JoinPath(app.sourceDir, cur);
        std::wstring d = DirName(full);
        if (IsDirectory(d)) initialDir = d;
    }
    std::wstring file = PickOpenFile(app.hwnd, T(titleZh, titleEn), initialDir, BaseName(cur),
                                     T(L"程序 (*.exe, *.bat, *.cmd)", L"Programs (*.exe, *.bat, *.cmd)"));
    if (file.empty()) return false;
    std::wstring normFile = NormalizePath(file);
    if (!IsPathInside(normFile, app.sourceDir) || IEquals(normFile, app.sourceDir)) {
        SetStatus(app, T(L"程序不在源文件夹内", L"Program is outside the source folder"),
                  T(L"请把要运行的程序放进源文件夹后再选择。", L"Copy the program into the source folder, then choose it again."), kDanger);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return false;
    }
    std::wstring rel = normFile.substr(NormalizePath(app.sourceDir).size());
    while (!rel.empty() && (rel.front() == L'\\' || rel.front() == L'/')) rel.erase(rel.begin());
    SetEditText(app, id, rel);
    ScheduleSave(app);
    return true;
}

void BrowseRun(BuilderApp& app) {
    if (!BrowseLauncherInto(app, ID_EDIT_RUN, L"选择释放完成后要运行的程序",
                            L"Choose the program to launch after extraction")) {
        return;
    }
    app.runAuto = false;
    app.runChecked = true;
    EnableEdit(app, ID_EDIT_RUN, true);
    EnableEdit(app, ID_EDIT_ARGS, true);
    EnableEdit(app, ID_EDIT_RUN64, app.arch == Arch::Dual);
    if (!app.statusTitle.empty() && app.statusColor.GetR() == kDanger.GetR() && app.statusColor.GetG() == kDanger.GetG()) {
        UpdateSourceStatus(app);
    }
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

// The launcher for 64-bit Windows, which only a dual-arch package carries.
void BrowseRun64(BuilderApp& app) {
    if (!BrowseLauncherInto(app, ID_EDIT_RUN64, L"选择 64 位 Windows 上要运行的程序",
                            L"Choose the program to launch on 64-bit Windows")) {
        return;
    }
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void ToggleRun(BuilderApp& app) {
    if (app.state == State::Building) return;
    ResetDoneIfNeeded(app);
    app.runChecked = !app.runChecked;
    if (app.runChecked) {
        std::wstring run = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_RUN)));
        if (run.empty() && !app.stats.suggested_exe.empty()) {
            app.runAuto = true;
            SetEditText(app, ID_EDIT_RUN, app.stats.suggested_exe);
        }
        EnableEdit(app, ID_EDIT_RUN, true);
        EnableEdit(app, ID_EDIT_ARGS, true);
        EnableEdit(app, ID_EDIT_RUN64, app.arch == Arch::Dual);
    } else {
        EnableEdit(app, ID_EDIT_RUN, false);
        EnableEdit(app, ID_EDIT_ARGS, false);
        EnableEdit(app, ID_EDIT_RUN64, false);
        // The last three options describe the launcher, so dropping the launcher drops them as
        // well. Otherwise the card would keep showing a tick that the packer quietly ignores.
        app.opts.delete_after_run = false;
        app.opts.desktop_shortcut = false;
        app.opts.start_menu_shortcut = false;
    }
    ScheduleSave(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void ToggleOption(BuilderApp& app, int index) {
    if (app.state == State::Building) return;
    if (index < 0 || index >= kOptCount) return;
    // Same rule as the hit test: a switch that needs a launcher does nothing until there is one.
    if (OptBlocked(app, index)) return;
    ResetDoneIfNeeded(app);
    OptFlag(app, index) = !OptFlag(app, index);
    if (index == 3 && app.opts.delete_after_run) {
        // Deleting the files makes the shortcuts meaningless, so they are dropped rather than left
        // ticked-but-grey: the packer must never receive a flag the window shows as off.
        app.opts.desktop_shortcut = false;
        app.opts.start_menu_shortcut = false;
    }
    ScheduleSave(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

// Icon and version overrides describe the package itself rather than what it installs, so these
// files may live anywhere: unlike the launcher they do not have to be inside the source folder.
void BrowseIcon(BuilderApp& app) {
    ResetDoneIfNeeded(app);
    std::wstring cur = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_ICON)));
    std::wstring initialDir = cur.empty() ? DirName(GetExePath()) : DirName(cur);
    std::wstring file = PickOpenFile(app.hwnd, T(L"选择单文件要显示的图标", L"Choose the icon for the package"),
                                     initialDir, cur.empty() ? std::wstring() : BaseName(cur),
                                     T(L"图标或程序 (*.ico, *.exe, *.dll)", L"Icons and programs (*.ico, *.exe, *.dll)"),
                                     L"*.ico;*.exe;*.dll;*.cpl;*.scr");
    if (file.empty()) return;
    std::wstring detail;
    if (!ProbeResourceSource(file, true, detail)) {
        SetStatus(app, T(L"这个文件里没有图标", L"That file has no icon"),
                  T(L"请选择 .ico 文件，或一个本身带图标的 .exe / .dll。", L"Choose an .ico file, or an .exe / .dll that already contains an icon."), kDanger);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }
    SetEditText(app, ID_EDIT_ICON, file);
    UpdateSourceStatus(app);
    ScheduleSave(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void BrowseVersion(BuilderApp& app) {
    ResetDoneIfNeeded(app);
    std::wstring cur = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_VERSION)));
    std::wstring initialDir = cur.empty() ? DirName(GetExePath()) : DirName(cur);
    std::wstring file = PickOpenFile(app.hwnd, T(L"选择提供版本信息的程序", L"Choose the program that supplies the version info"),
                                     initialDir, cur.empty() ? std::wstring() : BaseName(cur),
                                     T(L"程序 (*.exe, *.dll)", L"Programs (*.exe, *.dll)"),
                                     L"*.exe;*.dll;*.cpl;*.scr");
    if (file.empty()) return;
    std::wstring detail;
    if (!ProbeResourceSource(file, false, detail)) {
        SetStatus(app, T(L"这个文件里没有版本信息", L"That file has no version info"),
                  T(L"请选择一个带有属性/版本信息的 .exe 或 .dll。", L"Choose an .exe or .dll that has file properties."), kDanger);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }
    SetEditText(app, ID_EDIT_VERSION, file);
    UpdateSourceStatus(app);
    ScheduleSave(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

// ---------------------------------------------------------------------------
// Settings & presets
// ---------------------------------------------------------------------------

std::wstring NowStamp() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    return FormatStr(L"%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
}

// Snapshot of everything the window currently holds, in the same shape the settings files store.
BuilderSettings CaptureSettings(BuilderApp& app) {
    BuilderSettings s;
    s.source_dir = app.sourceDir;
    s.output_file = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_OUTPUT)));
    s.output_auto = app.outputAuto;
    s.target_dir = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_TARGET)));
    s.target_auto = app.targetAuto;
    s.target_base = app.targetBase;
    s.run_checked = app.runChecked;
    s.run_path = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_RUN)));
    // Arguments keep their spacing: a trailing space can be part of the command line.
    s.run_args = GetEditText(GetDlgItem(app.hwnd, ID_EDIT_ARGS));
    s.run_auto = app.runAuto;
    s.run_path_x64 = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_RUN64)));
    s.arch = app.arch == Arch::X86 ? 1 : (app.arch == Arch::Dual ? 2 : 0);
    s.icon_file = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_ICON)));
    s.version_source = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_VERSION)));
    s.package_name_en = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_NAME_EN)));
    s.level = app.level == Compression::Fast ? 0 : (app.level == Compression::Maximum ? 2 : 1);
    s.request_admin = app.opts.request_admin;
    s.silent = app.opts.silent;
    s.overwrite = app.opts.overwrite;
    s.delete_after_run = app.opts.delete_after_run;
    s.desktop_shortcut = app.opts.desktop_shortcut;
    s.start_menu_shortcut = app.opts.start_menu_shortcut;
    s.hide_dir = app.opts.hide_dir;
    s.hide_files = app.opts.hide_files;
    s.active_tab = app.activeTab;
    s.active_scheme = app.currentScheme;
    return s;
}

// Pushes a saved state into the window. Unlike SelectSource this does not derive anything from the
// source folder: a restored state must come back exactly as it was saved, including the output
// path and launcher the user may have typed by hand.
void ApplySettings(BuilderApp& app, const BuilderSettings& s) {
    app.state = State::Idle;
    app.dragOver = false;
    app.sourceDir = s.source_dir;
    app.stats = FolderStats{};
    app.sourceValid = false;
    if (!s.source_dir.empty() && IsDirectory(s.source_dir)) {
        FolderStats st;
        std::wstring err;
        if (ScanFolder(s.source_dir, st, err)) {
            app.stats = st;
            app.sourceValid = true;
        }
    }
    app.outputAuto = s.output_auto;
    app.targetAuto = s.target_auto;
    app.targetBase = s.target_base;
    app.runAuto = s.run_auto;
    app.runChecked = s.run_checked;
    app.arch = s.arch == 1 ? Arch::X86 : (s.arch == 2 ? Arch::Dual : Arch::X64);
    static const Compression kLevels[3] = { Compression::Fast, Compression::Standard, Compression::Maximum };
    app.level = kLevels[s.level < 0 ? 1 : (s.level > 2 ? 2 : s.level)];
    app.opts.request_admin = s.request_admin;
    app.opts.silent = s.silent;
    app.opts.overwrite = s.overwrite;
    app.opts.delete_after_run = s.delete_after_run;
    app.opts.desktop_shortcut = s.desktop_shortcut;
    app.opts.start_menu_shortcut = s.start_menu_shortcut;
    app.opts.hide_dir = s.hide_dir;
    app.opts.hide_files = s.hide_files;

    // SetEditText suppresses the change notifications, so outputAuto / runAuto / targetAuto are
    // not overwritten by the text being put back into the fields.
    SetEditText(app, ID_EDIT_OUTPUT, s.output_file);
    SetEditText(app, ID_EDIT_TARGET, s.target_dir);
    SetEditText(app, ID_EDIT_RUN, s.run_path);
    SetEditText(app, ID_EDIT_ARGS, s.run_args);
    SetEditText(app, ID_EDIT_ICON, s.icon_file);
    SetEditText(app, ID_EDIT_VERSION, s.version_source);
    SetEditText(app, ID_EDIT_NAME_EN, s.package_name_en);
    SetEditText(app, ID_EDIT_RUN64, s.run_path_x64);
    EnableEdit(app, ID_EDIT_RUN, app.runChecked);
    EnableEdit(app, ID_EDIT_ARGS, app.runChecked);
    EnableEdit(app, ID_EDIT_RUN64, app.runChecked && app.arch == Arch::Dual);

    if (app.sourceValid) {
        UpdateSourceStatus(app);
    } else if (!app.sourceDir.empty()) {
        // The folder moved or the drive is not attached. Keep the path so the state still compares
        // equal to the preset it came from, but say why nothing will build until it is back.
        SetStatus(app, T(L"找不到源文件夹", L"Source folder not found"), app.sourceDir, kDanger);
    } else {
        SetReadyStatus(app);
    }
    BuildButtons(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void ScheduleSave(BuilderApp& app) {
    if (!app.hwnd) return;
    // A single timer id: SetTimer replaces the pending one, so typing does not queue up writes.
    SetTimer(app.hwnd, kTimerSave, kSaveDelayMs, nullptr);
}

void SaveStateNow(BuilderApp& app) {
    if (!app.hwnd) return;
    KillTimer(app.hwnd, kTimerSave);
    SaveLastState(CaptureSettings(app));
}

int FindScheme(const BuilderApp& app, const std::wstring& name) {
    for (size_t i = 0; i < app.presets.size(); ++i) {
        if (IEquals(app.presets[i].name, name)) return (int)i;
    }
    return -1;
}

// True when the window no longer matches the preset it was loaded from / saved as. The comparison
// runs over the serialized form, which is exactly the parameter block - the open tab and the
// selected preset name are deliberately not part of it.
bool SchemeDirty(BuilderApp& app) {
    if (app.currentScheme.empty()) return false;
    return SerializeSettings(CaptureSettings(app)) != app.schemeSnapshot;
}

std::wstring SuggestSchemeName(BuilderApp& app) {
    if (!app.currentScheme.empty()) return app.currentScheme;
    std::wstring name;
    if (!app.sourceDir.empty()) name = StripPackagingSuffix(BaseName(app.sourceDir));
    if (name.empty()) {
        const std::wstring out = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_OUTPUT)));
        if (!out.empty()) name = StripPackagingSuffix(FileStem(out));
    }
    if (name.empty()) name = T(L"方案", L"Preset");
    std::wstring candidate = name;
    for (int k = 2; FindScheme(app, candidate) >= 0; ++k) candidate = FormatStr(L"%s %d", name.c_str(), k);
    return candidate;
}

// ---------------------------------------------------------------------------
// "Save preset" name prompt
// ---------------------------------------------------------------------------

constexpr float kPromptW = 440.0f;
constexpr float kPromptH = 196.0f;

struct PromptCtx {
    BuilderApp* app = nullptr;
    HWND hwnd = nullptr;
    HWND edit = nullptr;
    HFONT editFont = nullptr;
    HBRUSH fieldBrush = nullptr;
    std::wstring text;
    bool accepted = false;
    bool done = false;
    float scale = 1.0f;
    int hover = 0;
    int pressed = 0;
    BackBuffer bb;
    ~PromptCtx() {
        if (fieldBrush) DeleteObject(fieldBrush);
        if (editFont) DeleteObject(editFont);
    }
    RectF FieldRect() const { return RectF(24.0f, 58.0f, kPromptW - 48.0f, 38.0f); }
    RectF OkRect() const { return RectF(kPromptW - 24.0f - 88.0f, kPromptH - 24.0f - 36.0f, 88.0f, 36.0f); }
    RectF CancelRect() const {
        return RectF(kPromptW - 24.0f - 88.0f - 10.0f - 88.0f, kPromptH - 24.0f - 36.0f, 88.0f, 36.0f);
    }
};

int PromptHit(const PromptCtx& p, float x, float y) {
    auto in = [&](const RectF& r) { return x >= r.X && x <= r.X + r.Width && y >= r.Y && y <= r.Y + r.Height; };
    if (in(p.OkRect())) return 1;
    if (in(p.CancelRect())) return 2;
    return 0;
}

void PaintPrompt(PromptCtx& p, HDC hdc, int W, int H) {
    BuilderApp& app = *p.app;
    p.bb.Ensure(hdc, W, H);
    if (!p.bb.hdc) return;
    Graphics g(p.bb.hdc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.ScaleTransform(p.scale, p.scale);

    SolidBrush bg(kWhite);
    g.FillRectangle(&bg, 0.0f, 0.0f, kPromptW, kPromptH);
    SolidBrush rule(kAccent);
    g.FillRectangle(&rule, 0.0f, 0.0f, kPromptW, 3.0f);
    DrawText(g, T(L"方案名称", L"Preset name"), 24.0f, 26.0f, kPromptW - 48.0f, 24.0f, app.fonts.bodyBold, kText,
             HAlign::Left, VAlign::Middle, true);

    // Only the frame is painted here; the text belongs to the edit control sitting inside it.
    const RectF fr = p.FieldRect();
    SolidBrush fb(kWhite);
    FillRoundRect(g, fr.X, fr.Y, fr.Width, fr.Height, 9.0f, fb);
    if (p.edit && GetFocus() == p.edit) {
        Pen glow(WithAlpha(kAccent, 38), 3.5f);
        DrawRoundRect(g, fr.X + 0.5f, fr.Y + 0.5f, fr.Width - 1.0f, fr.Height - 1.0f, 9.0f, glow);
        Pen border(kAccent, 1.5f);
        DrawRoundRect(g, fr.X + 0.5f, fr.Y + 0.5f, fr.Width - 1.0f, fr.Height - 1.0f, 9.0f, border);
    } else {
        Pen border(kBorderStrong, 1.0f);
        DrawRoundRect(g, fr.X + 0.5f, fr.Y + 0.5f, fr.Width - 1.0f, fr.Height - 1.0f, 9.0f, border);
    }
    // Wrapped rather than single-line: the English sentence is too long for the card at one line.
    DrawTextWrapped(g, T(L"保存后可在“方案”下拉里一键切换；同名方案会被覆盖。",
                          L"It appears in the Preset list for one-click switching; an existing name is overwritten."),
                    24.0f, 100.0f, kPromptW - 48.0f, 34.0f, app.fonts.tiny, kTextMuted);

    struct Item { int id; RectF r; const wchar_t* text; bool primary; };
    Item items[2] = {
        { 1, p.OkRect(), T(L"保存", L"Save"), true },
        { 2, p.CancelRect(), T(L"取消", L"Cancel"), false },
    };
    for (auto& it : items) {
        const bool hover = p.hover == it.id;
        const bool pressed = p.pressed == it.id && hover;
        const float dy = pressed ? 1.0f : 0.0f;
        RectF r(it.r.X, it.r.Y + dy, it.r.Width, it.r.Height);
        if (it.primary) {
            SolidBrush br(pressed ? kInkPressed : (hover ? kInkHover : kInk));
            FillRoundRect(g, r.X, r.Y, r.Width, r.Height, 10.0f, br);
            DrawText(g, it.text, r.X, r.Y, r.Width, r.Height, app.fonts.primary, kWhite, HAlign::Center, VAlign::Middle, true);
        } else {
            SolidBrush sb(pressed ? Color(255, 236, 240, 247) : (hover ? Color(255, 248, 250, 252) : kWhite));
            FillRoundRect(g, r.X, r.Y, r.Width, r.Height, 10.0f, sb);
            Pen border(hover ? Color(255, 180, 193, 214) : kBorderStrong, 1.0f);
            DrawRoundRect(g, r.X + 0.5f, r.Y + 0.5f, r.Width - 1.0f, r.Height - 1.0f, 10.0f, border);
            DrawText(g, it.text, r.X, r.Y, r.Width, r.Height, app.fonts.button, Color(255, 52, 64, 84), HAlign::Center,
                     VAlign::Middle, true);
        }
    }
    BitBlt(hdc, 0, 0, W, H, p.bb.hdc, 0, 0, SRCCOPY);
}

void PromptAccept(PromptCtx& p) {
    if (!p.edit) return;
    const std::wstring t = Trim(GetEditText(p.edit));
    if (t.empty()) {
        // A nameless preset cannot be picked from the list, so stay open instead of closing with
        // nothing to show for it.
        MessageBeep(MB_ICONWARNING);
        SetFocus(p.edit);
        return;
    }
    p.text = t;
    p.accepted = true;
    p.done = true;
    if (p.hwnd) DestroyWindow(p.hwnd);
}

LRESULT CALLBACK PromptProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    PromptCtx* p = (PromptCtx*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
        p = (PromptCtx*)cs->lpCreateParams;
        p->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)p);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (p) {
            RECT rc; GetClientRect(hwnd, &rc);
            PaintPrompt(*p, hdc, rc.right - rc.left, rc.bottom - rc.top);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
        if (p && p->fieldBrush && (HWND)lp == p->edit) {
            SetTextColor((HDC)wp, RGB(16, 24, 40));
            SetBkColor((HDC)wp, RGB(255, 255, 255));
            return (LRESULT)p->fieldBrush;
        }
        break;
    case WM_MOUSEMOVE: {
        if (!p) break;
        const int id = PromptHit(*p, (float)GET_X_LPARAM(lp) / p->scale, (float)GET_Y_LPARAM(lp) / p->scale);
        if (id != p->hover) { p->hover = id; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    }
    case WM_SETCURSOR:
        if (p && LOWORD(lp) == HTCLIENT) {
            POINT pt; GetCursorPos(&pt); ScreenToClient(hwnd, &pt);
            if (PromptHit(*p, (float)pt.x / p->scale, (float)pt.y / p->scale)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDOWN: {
        if (!p) break;
        const int id = PromptHit(*p, (float)GET_X_LPARAM(lp) / p->scale, (float)GET_Y_LPARAM(lp) / p->scale);
        if (id) { p->pressed = id; SetCapture(hwnd); InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (!p) break;
        const int id = PromptHit(*p, (float)GET_X_LPARAM(lp) / p->scale, (float)GET_Y_LPARAM(lp) / p->scale);
        const int pressed = p->pressed;
        p->pressed = 0;
        if (GetCapture() == hwnd) ReleaseCapture();
        if (id && id == pressed) {
            if (id == 1) { PromptAccept(*p); return 0; }
            p->done = true;
            DestroyWindow(hwnd);
            return 0;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_CLOSE:
        if (p) p->done = true;
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (p) p->done = true;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Modal name prompt in the same visual language as the window. Returns false when cancelled.
bool PromptPresetName(BuilderApp& app, const std::wstring& initial, std::wstring& out) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = PromptProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"FolderPackPromptClass";
        RegisterClassExW(&wc);
        registered = true;
    }

    PromptCtx p;
    p.app = &app;
    p.scale = app.scale;
    p.fieldBrush = CreateSolidBrush(RGB(255, 255, 255));
    p.editFont = MakeEditFont(app.lang, 13.0f, app.scale);

    const std::wstring title = T(L"保存方案", L"Save preset");
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    RECT rc{ 0, 0, (LONG)(kPromptW * p.scale + 0.5f), (LONG)(kPromptH * p.scale + 0.5f) };
    AdjustWindowRectEx(&rc, style, FALSE, WS_EX_DLGMODALFRAME);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    RECT own{};
    GetWindowRect(app.hwnd, &own);
    int x = own.left + ((own.right - own.left) - w) / 2;
    int y = own.top + ((own.bottom - own.top) - h) / 2;
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    if (x + w > wa.right) x = wa.right - w;
    if (y + h > wa.bottom) y = wa.bottom - h;
    if (x < wa.left) x = wa.left;
    if (y < wa.top) y = wa.top;

    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"FolderPackPromptClass", title.c_str(), style | WS_CLIPCHILDREN,
                                x, y, w, h, app.hwnd, nullptr, GetModuleHandleW(nullptr), &p);
    if (!hwnd) return false;
    ApplyWindowChrome(hwnd, true, true);

    const RectF fr = p.FieldRect();
    const float s = p.scale;
    p.edit = CreateWindowExW(0, L"EDIT", initial.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                             (int)((fr.X + 10.0f) * s + 0.5f), (int)((fr.Y + (fr.Height - 24.0f) / 2.0f) * s + 0.5f),
                             (int)((fr.Width - 20.0f) * s + 0.5f), (int)(24.0f * s + 0.5f), hwnd,
                             (HMENU)(INT_PTR)201, GetModuleHandleW(nullptr), nullptr);
    if (p.edit) {
        SendMessageW(p.edit, WM_SETFONT, (WPARAM)p.editFont, TRUE);
        SendMessageW(p.edit, EM_SETLIMITTEXT, 120, 0);
        SendMessageW(p.edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(0, 0));
    }

    EnableWindow(app.hwnd, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    if (p.edit) {
        SetFocus(p.edit);
        SendMessageW(p.edit, EM_SETSEL, 0, -1);  // typing replaces the suggested name
    }
    UpdateWindow(hwnd);

    MSG msg;
    while (!p.done && ui::NextMessage(msg)) {
        // The field holds the keyboard, so Enter and Esc are filtered here: the window procedure
        // would never see them.
        if (msg.message == WM_KEYDOWN && (msg.wParam == VK_RETURN || msg.wParam == VK_ESCAPE)) {
            if (msg.wParam == VK_RETURN) PromptAccept(p);
            else p.done = true;
            if (p.done) break;
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (IsWindow(hwnd)) DestroyWindow(hwnd);
    EnableWindow(app.hwnd, TRUE);
    SetForegroundWindow(app.hwnd);
    InvalidateRect(app.hwnd, nullptr, FALSE);
    if (p.accepted) out = p.text;
    return p.accepted;
}

// ---------------------------------------------------------------------------
// Modal message box
// ---------------------------------------------------------------------------
// The system MessageBox carries the OS font, the OS button shape and - on a Chinese system - the
// OS button captions even in the English UI, so it visibly breaks the window. Everything here is
// painted with the same primitives as the preset prompt: white card, ember rule along the top,
// one filled primary and one outlined secondary.

constexpr float kMsgW = 452.0f;
constexpr float kMsgPad = 26.0f;
constexpr float kMsgBtnH = 38.0f;
constexpr float kMsgBtnMinW = 86.0f;

float TextW(Graphics& g, const std::wstring& s, Font* f);

struct MsgCtx {
    BuilderApp* app = nullptr;
    HWND hwnd = nullptr;
    std::wstring headline;
    std::wstring body;
    std::wstring okText;
    std::wstring cancelText;  // empty: a single-button notice
    bool destructive = false;
    bool result = false;
    bool done = false;
    float scale = 1.0f;
    float w = kMsgW;
    float h = 200.0f;
    float bodyY = 62.0f;
    float bodyH = 40.0f;
    float btnY = 140.0f;
    float okW = kMsgBtnMinW;
    float cancelW = kMsgBtnMinW;
    int hover = 0;
    int pressed = 0;
    BackBuffer bb;

    bool TwoButtons() const { return !cancelText.empty(); }
    RectF OkRect() const { return RectF(w - kMsgPad - okW, btnY, okW, kMsgBtnH); }
    RectF CancelRect() const {
        return RectF(w - kMsgPad - okW - 10.0f - cancelW, btnY, cancelW, kMsgBtnH);
    }
};

// Height the text will occupy once wrapped into `w`. Measured without the DPI transform because
// the fonts are already sized in logical pixels.
float MeasureWrappedH(const std::wstring& s, Font* f, float w) {
    if (!f || s.empty()) return 0.0f;
    float h = 0.0f;
    HDC screen = GetDC(nullptr);
    {
        Graphics g(screen);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
        StringFormat fmt;
        fmt.SetAlignment(StringAlignmentNear);
        fmt.SetLineAlignment(StringAlignmentNear);
        RectF box;
        g.MeasureString(s.c_str(), (INT)s.size(), f, RectF(0.0f, 0.0f, w, 4000.0f), &fmt, &box);
        h = box.Height;
    }
    ReleaseDC(nullptr, screen);
    return h;
}

int MsgHit(const MsgCtx& m, float x, float y) {
    auto in = [&](const RectF& r) { return x >= r.X && x <= r.X + r.Width && y >= r.Y && y <= r.Y + r.Height; };
    if (in(m.OkRect())) return 1;
    if (m.TwoButtons() && in(m.CancelRect())) return 2;
    return 0;
}

void PaintMsg(MsgCtx& m, HDC hdc, int W, int H) {
    BuilderApp& app = *m.app;
    m.bb.Ensure(hdc, W, H);
    if (!m.bb.hdc) return;
    Graphics g(m.bb.hdc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.ScaleTransform(m.scale, m.scale);

    SolidBrush bg(kWhite);
    g.FillRectangle(&bg, 0.0f, 0.0f, m.w, m.h);
    SolidBrush rule(kAccent);
    g.FillRectangle(&rule, 0.0f, 0.0f, m.w, 3.0f);

    DrawText(g, m.headline, kMsgPad, 24.0f, m.w - kMsgPad * 2.0f, 26.0f, app.fonts.cardTitle, kText, HAlign::Left,
             VAlign::Middle, true);
    if (!m.body.empty()) {
        DrawTextWrapped(g, m.body, kMsgPad, m.bodyY, m.w - kMsgPad * 2.0f, m.bodyH + 2.0f, app.fonts.body,
                        kTextSecondary);
    }

    struct Item { int id; RectF r; const wchar_t* text; bool primary; };
    Item items[2] = {
        { 1, m.OkRect(), m.okText.c_str(), true },
        { 2, m.CancelRect(), m.TwoButtons() ? m.cancelText.c_str() : L"", false },
    };
    for (auto& it : items) {
        if (it.id == 2 && !m.TwoButtons()) continue;
        const bool hover = m.hover == it.id;
        const bool pressed = m.pressed == it.id && hover;
        const float dy = pressed ? 1.0f : 0.0f;
        const RectF r(it.r.X, it.r.Y + dy, it.r.Width, it.r.Height);
        if (it.primary) {
            // Ember for anything that destroys or overwrites; ink for a plain acknowledgement.
            const Color base = m.destructive ? kAccent : kInk;
            const Color hot = m.destructive ? kAccentHover : kInkHover;
            const Color down = m.destructive ? kAccentPressed : kInkPressed;
            SolidBrush br(pressed ? down : (hover ? hot : base));
            FillRoundRect(g, r.X, r.Y, r.Width, r.Height, 10.0f, br);
            DrawText(g, it.text, r.X, r.Y, r.Width, r.Height, app.fonts.primary, kWhite, HAlign::Center,
                     VAlign::Middle, true);
        } else {
            SolidBrush sb(pressed ? Color(255, 236, 240, 247) : (hover ? Color(255, 248, 250, 252) : kWhite));
            FillRoundRect(g, r.X, r.Y, r.Width, r.Height, 10.0f, sb);
            Pen border(hover ? Color(255, 180, 193, 214) : kBorderStrong, 1.0f);
            DrawRoundRect(g, r.X + 0.5f, r.Y + 0.5f, r.Width - 1.0f, r.Height - 1.0f, 10.0f, border);
            DrawText(g, it.text, r.X, r.Y, r.Width, r.Height, app.fonts.button, Color(255, 52, 64, 84),
                     HAlign::Center, VAlign::Middle, true);
        }
    }
    BitBlt(hdc, 0, 0, W, H, m.bb.hdc, 0, 0, SRCCOPY);
}

void MsgChoose(MsgCtx& m, bool ok) {
    m.result = ok;
    m.done = true;
    if (m.hwnd) DestroyWindow(m.hwnd);
}

LRESULT CALLBACK MsgProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    MsgCtx* m = (MsgCtx*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
        m = (MsgCtx*)cs->lpCreateParams;
        m->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)m);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (m) {
            RECT rc; GetClientRect(hwnd, &rc);
            PaintMsg(*m, hdc, rc.right - rc.left, rc.bottom - rc.top);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (!m) break;
        const int id = MsgHit(*m, (float)GET_X_LPARAM(lp) / m->scale, (float)GET_Y_LPARAM(lp) / m->scale);
        if (id != m->hover) { m->hover = id; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    }
    case WM_SETCURSOR:
        if (m && LOWORD(lp) == HTCLIENT) {
            POINT pt; GetCursorPos(&pt); ScreenToClient(hwnd, &pt);
            if (MsgHit(*m, (float)pt.x / m->scale, (float)pt.y / m->scale)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDOWN: {
        if (!m) break;
        const int id = MsgHit(*m, (float)GET_X_LPARAM(lp) / m->scale, (float)GET_Y_LPARAM(lp) / m->scale);
        if (id) { m->pressed = id; SetCapture(hwnd); InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (!m) break;
        const int id = MsgHit(*m, (float)GET_X_LPARAM(lp) / m->scale, (float)GET_Y_LPARAM(lp) / m->scale);
        const int pressed = m->pressed;
        m->pressed = 0;
        if (GetCapture() == hwnd) ReleaseCapture();
        if (id && id == pressed) {
            MsgChoose(*m, id == 1);
            return 0;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN: {
        if (!m) break;
        // Nothing in here owns the keyboard, so the keys land on this window directly.
        if (wp == VK_ESCAPE) {
            if (m->TwoButtons()) MsgChoose(*m, false);
            return 0;
        }
        if (wp == VK_RETURN) {
            // The default button follows the safe answer: Enter must not delete or overwrite.
            MsgChoose(*m, !m->destructive);
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        if (m) m->done = true;
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (m) m->done = true;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool ShowMsgBox(BuilderApp& app, const std::wstring& headline, const std::wstring& body,
                const std::wstring& okText, const std::wstring& cancelText, bool destructive) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = MsgProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"FolderPackMsgClass";
        RegisterClassExW(&wc);
        registered = true;
    }

    MsgCtx m;
    m.app = &app;
    m.scale = app.scale;
    m.headline = headline;
    m.body = body;
    m.okText = okText;
    m.cancelText = cancelText;
    m.destructive = destructive;

    // Sizes first: the buttons are measured against their captions, the card against the body.
    HDC screen = GetDC(nullptr);
    {
        Graphics g(screen);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
        m.okW = TextW(g, m.okText, app.fonts.button) + 36.0f;
        if (m.okW < kMsgBtnMinW) m.okW = kMsgBtnMinW;
        if (m.TwoButtons()) {
            m.cancelW = TextW(g, m.cancelText, app.fonts.button) + 36.0f;
            if (m.cancelW < kMsgBtnMinW) m.cancelW = kMsgBtnMinW;
        }
    }
    ReleaseDC(nullptr, screen);

    m.bodyH = MeasureWrappedH(m.body, app.fonts.body, kMsgW - kMsgPad * 2.0f);
    if (m.body.empty()) {
        m.bodyY = 52.0f;
        m.bodyH = 0.0f;
        m.btnY = m.bodyY + 8.0f;
    } else {
        m.btnY = m.bodyY + m.bodyH + 22.0f;
    }
    m.h = m.btnY + kMsgBtnH + kMsgPad;

    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    RECT rc{ 0, 0, (LONG)(m.w * m.scale + 0.5f), (LONG)(m.h * m.scale + 0.5f) };
    AdjustWindowRectEx(&rc, style, FALSE, WS_EX_DLGMODALFRAME);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    RECT own{};
    GetWindowRect(app.hwnd, &own);
    int x = own.left + ((own.right - own.left) - w) / 2;
    int y = own.top + ((own.bottom - own.top) - h) / 2;
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    if (x + w > wa.right) x = wa.right - w;
    if (y + h > wa.bottom) y = wa.bottom - h;
    if (x < wa.left) x = wa.left;
    if (y < wa.top) y = wa.top;

    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"FolderPackMsgClass", L"FolderPack", style, x, y, w, h,
                                app.hwnd, nullptr, GetModuleHandleW(nullptr), &m);
    if (!hwnd) return false;
    ApplyWindowChrome(hwnd, true, true);

    EnableWindow(app.hwnd, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);
    UpdateWindow(hwnd);

    ui::PumpUntil(&m.done);
    if (IsWindow(hwnd)) DestroyWindow(hwnd);
    EnableWindow(app.hwnd, TRUE);
    SetForegroundWindow(app.hwnd);
    InvalidateRect(app.hwnd, nullptr, FALSE);
    return m.result;
}

// Yes/No question. The affirmative button is the safe answer only when nothing is destroyed.
bool ConfirmBox(BuilderApp& app, const std::wstring& headline, const std::wstring& body,
                const std::wstring& okText, const std::wstring& cancelText, bool destructive) {
    return ShowMsgBox(app, headline, body, okText, cancelText, destructive);
}

// Single-button acknowledgement.
bool NoticeBox(BuilderApp& app, const std::wstring& headline, const std::wstring& body) {
    return ShowMsgBox(app, headline, body, T(L"知道了", L"OK"), std::wstring(), false);
}

// ---------------------------------------------------------------------------
// Preset bar actions
// ---------------------------------------------------------------------------

void LoadScheme(BuilderApp& app, int index) {
    if (app.state == State::Building) return;
    if (index < 0 || index >= (int)app.presets.size()) return;
    app.currentScheme = app.presets[index].name;
    ApplySettings(app, app.presets[index].settings);
    // Snapshot what the window actually holds now, so a preset pointing at a folder that has moved
    // away is not immediately reported as "modified" by the user's next glance at the bar.
    app.schemeSnapshot = SerializeSettings(CaptureSettings(app));
    ScheduleSave(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void OpenSchemeMenu(BuilderApp& app) {
    if (app.state == State::Building || app.menuOpen) return;
    std::vector<ComboRow> rows;
    ComboRow h;
    h.kind = ComboRow::Header;
    h.label = T(L"已保存的方案", L"Saved presets");
    rows.push_back(h);
    int selected = -1;
    for (size_t i = 0; i < app.presets.size(); ++i) {
        const Preset& p = app.presets[i];
        ComboRow r;
        r.label = p.name;
        r.value = FormatInt((uint64_t)i);
        if (!p.settings.source_dir.empty()) r.hint = p.settings.source_dir;
        else if (!p.settings.target_dir.empty()) r.hint = p.settings.target_dir;
        else r.hint = T(L"（未设置源文件夹）", L"(no source folder)");
        r.meta = p.saved_at;
        if (IEquals(p.name, app.currentScheme)) selected = (int)rows.size();
        rows.push_back(r);
    }
    if (app.presets.empty()) {
        ComboRow r;
        r.label = T(L"还没有保存的方案", L"No saved presets yet");
        r.hint = T(L"点击右侧的“保存方案…”把当前设置存成一个方案",
                   L"Use \"Save…\" on the right to store the current settings as a preset");
        rows.push_back(r);  // empty value: picking it does nothing
    }
    app.menuOpen = true;
    const int pick = ui::ShowComboMenu(app.hwnd, GetLayout(app).schemeField, rows, app.scale,
                                       app.fonts.body, app.fonts.small, app.fonts.badge, selected);
    app.menuOpen = false;
    if (pick < 0 || pick >= (int)rows.size() || rows[pick].value.empty()) return;
    LoadScheme(app, _wtoi(rows[pick].value.c_str()));
}

void SaveScheme(BuilderApp& app) {
    if (app.state == State::Building) return;
    std::wstring name;
    if (!PromptPresetName(app, SuggestSchemeName(app), name)) return;
    name = Trim(name);
    if (name.empty()) return;

    const int existing = FindScheme(app, name);
    if (existing >= 0 && !IEquals(name, app.currentScheme)) {
        const std::wstring msg = FormatStr(T(L"已存在名为「%s」的方案，是否覆盖？", L"A preset named \"%s\" already exists. Overwrite it?"), name.c_str());
        if (!ConfirmBox(app, T(L"覆盖方案", L"Overwrite preset"), msg, T(L"覆盖", L"Overwrite"),
                        T(L"取消", L"Cancel"), true)) return;
    }

    Preset p;
    p.name = name;
    p.saved_at = NowStamp();
    p.settings = CaptureSettings(app);

    std::vector<Preset> next = app.presets;
    if (existing >= 0) next[existing] = p;
    else next.push_back(p);
    if (!SavePresets(next)) {
        NoticeBox(app, T(L"方案保存失败", L"Could not save the preset"),
                  FormatStr(T(L"无法写入方案文件，请检查文档目录是否可写：\n%s",
                              L"Cannot write the presets file. Check that the Documents folder is writable:\n%s"),
                            PresetsFile().c_str()));
        SetStatus(app, T(L"方案保存失败", L"Could not save the preset"), PresetsFile(), kDanger);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }
    app.presets = next;
    app.currentScheme = name;
    app.schemeSnapshot = SerializeSettings(CaptureSettings(app));
    ScheduleSave(app);
    SetStatus(app, T(L"方案已保存", L"Preset saved"),
              FormatStr(T(L"「%s」已保存，可在“方案”下拉中随时切换。", L"\"%s\" saved - pick it from the Preset list any time."), name.c_str()),
              kSuccess);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void DeleteScheme(BuilderApp& app) {
    if (app.state == State::Building || app.currentScheme.empty()) return;
    const std::wstring name = app.currentScheme;
    const int idx = FindScheme(app, name);
    if (idx < 0) {
        app.currentScheme.clear();
        ScheduleSave(app);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }
    // The headline already says "Delete preset", so the body starts with the name instead of
    // repeating the verb - the card reads as one sentence rather than a title plus an echo.
    const std::wstring msg = FormatStr(T(L"「%s」会从方案列表里移除。当前窗口里的设置不会被清空，只是不再保存为该方案。",
                                        L"\"%s\" is removed from the preset list. The settings in this window stay as they are; they are just no longer stored under that name."),
                                      name.c_str());
    if (!ConfirmBox(app, T(L"删除方案", L"Delete preset"), msg, T(L"删除", L"Delete"), T(L"取消", L"Cancel"), true))
        return;

    std::vector<Preset> next = app.presets;
    next.erase(next.begin() + idx);
    if (!SavePresets(next)) {
        SetStatus(app, T(L"无法写入方案文件", L"Cannot write the presets file"), PresetsFile(), kDanger);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }
    app.presets = next;
    app.currentScheme.clear();
    ScheduleSave(app);
    SetStatus(app, T(L"方案已删除", L"Preset deleted"),
              FormatStr(T(L"「%s」已从方案列表中移除。", L"\"%s\" was removed from the Preset list."), name.c_str()), kTextMuted);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void SetActiveTab(BuilderApp& app, int tab) {
    if (tab < 0 || tab >= kTabCount || tab == app.activeTab) return;
    app.activeTab = tab;
    // The window keeps one fixed height: only the panel's content and the visible edits change.
    UpdateVisibleEdits(app);
    ScheduleSave(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

// ---------------------------------------------------------------------------
// Drag & drop target
// ---------------------------------------------------------------------------

std::vector<std::wstring> ExtractDroppedFolders(IDataObject* data) {
    std::vector<std::wstring> dirs;
    if (!data) return dirs;
    FORMATETC fe{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM stg{};
    if (FAILED(data->GetData(&fe, &stg))) return dirs;
    HDROP hDrop = (HDROP)stg.hGlobal;
    UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < count; ++i) {
        UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
        if (len == 0) continue;
        std::wstring path(len + 1, L'\0');
        DragQueryFileW(hDrop, i, &path[0], len + 1);
        path.resize(len);
        if (IsDirectory(path)) dirs.push_back(path);
    }
    ReleaseStgMedium(&stg);
    return dirs;
}

class BuilderDropTarget : public IDropTarget {
public:
    explicit BuilderDropTarget(BuilderApp* app) : app_(app) {}
    virtual ~BuilderDropTarget() = default;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IDropTarget) { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        bool ok = app_->state != State::Building && !ExtractDroppedFolders(data).empty();
        if (ok) { app_->dragOver = true; InvalidateRect(app_->hwnd, nullptr, FALSE); }
        *effect = ok ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override {
        *effect = (app_->dragOver && app_->state != State::Building) ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        if (app_->dragOver) { app_->dragOver = false; InvalidateRect(app_->hwnd, nullptr, FALSE); }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL, DWORD* effect) override {
        *effect = DROPEFFECT_NONE;
        app_->dragOver = false;
        auto dirs = ExtractDroppedFolders(data);
        if (!dirs.empty() && app_->state != State::Building) {
            SelectSource(*app_, dirs[0]);
            *effect = DROPEFFECT_COPY;
        } else {
            SetStatus(*app_, T(L"无法导入", L"Import failed"),
                      T(L"请拖入一个文件夹（不是文件）。", L"Please drop a folder (not a file)."), kDanger);
            InvalidateRect(app_->hwnd, nullptr, FALSE);
        }
        return S_OK;
    }
private:
    LONG ref_ = 1;
    BuilderApp* app_;
};

// ---------------------------------------------------------------------------
// Building
// ---------------------------------------------------------------------------

bool ProgressCallback(const PackProgress& p, void* user) {
    BuilderApp* app = (BuilderApp*)user;
    if (app->cancel.load(std::memory_order_relaxed)) return false;
    uint64_t now = GetTickCount64();
    if (now - app->lastPostTick < 33) return true;
    app->lastPostTick = now;
    ProgressMsg* m = new ProgressMsg();
    m->permille = p.permille;
    m->filesDone = p.files_done;
    m->filesTotal = p.files_total;
    m->rawDone = p.raw_done;
    m->rawTotal = p.raw_total;
    m->current = p.current_file;
    if (!PostMessageW(app->hwnd, WM_APP_PROGRESS, 0, (LPARAM)m)) delete m;
    return true;
}

DWORD WINAPI BuildThread(LPVOID param) {
    BuilderApp* app = (BuilderApp*)param;
    DoneMsg* m = new DoneMsg();
    // The stub that goes into the package follows the chosen architecture; for a dual package it
    // is the 32-bit one, which both Windows families can start.
    const std::vector<uint8_t>& stub = app->job.arch == Arch::X64 ? app->stub : app->stub32;
    m->result = PackBuild(app->job, stub.data(), stub.size(), ProgressCallback, app);
    if (!PostMessageW(app->hwnd, WM_APP_DONE, 0, (LPARAM)m)) delete m;
    return 0;
}

void LocalizedPackError(const BuilderApp& app, PackError code, const std::wstring& detail, std::wstring& title, std::wstring& sub) {
    bool zh = app.lang == UiLang::Zh;
    switch (code) {
    case PackError::NoStub:
        title = zh ? L"内部错误" : L"Internal error";
        sub = zh ? L"缺少内置的释放模块，请重新下载完整的 FolderPack.exe。" : L"The built-in extractor stub is missing. Please use the complete FolderPack.exe.";
        break;
    case PackError::SourceMissing:
        title = zh ? L"找不到源文件夹" : L"Source folder not found";
        sub = detail;
        break;
    case PackError::SourceEmpty:
        title = zh ? L"源文件夹为空" : L"The source folder is empty";
        sub = zh ? L"源文件夹中没有可打包的文件。" : L"There are no files to package in the source folder.";
        break;
    case PackError::OutputInSource:
        title = zh ? L"输出位置无效" : L"Invalid output location";
        sub = zh ? L"输出文件不能放在源文件夹内，请选择其他位置。" : L"The output file cannot be placed inside the source folder. Choose another location.";
        break;
    case PackError::InvalidRun:
        title = zh ? L"启动程序无效" : L"Invalid launcher";
        sub = (zh ? L"找不到要运行的程序：" : L"The program to run was not found: ") + detail;
        break;
    case PackError::StubArchMismatch:
        title = zh ? L"释放模块位数不符" : L"Extractor stub does not match";
        sub = zh ? L"内置的释放模块与所选架构不一致，这通常意味着 FolderPack.exe 自身的构建有问题，请重新下载完整版本。"
                 : L"The built-in extractor does not match the chosen architecture. That points at a bad build of FolderPack.exe itself; download a complete copy again.";
        break;
    case PackError::InvalidIcon:
        title = zh ? L"无法使用所选的图标" : L"Cannot use the selected icon";
        sub = (zh ? L"请选择 .ico 文件，或一个带图标的 .exe / .dll：" : L"Choose an .ico file, or an .exe / .dll that contains an icon: ") + detail;
        break;
    case PackError::InvalidVersion:
        title = zh ? L"无法使用所选的版本信息" : L"Cannot use the selected version source";
        sub = (zh ? L"请选择一个带有版本属性的 .exe / .dll：" : L"Choose an .exe / .dll that has file properties: ") + detail;
        break;
    case PackError::OutputCreate:
        title = zh ? L"无法创建输出文件" : L"Cannot create the output file";
        sub = detail;
        break;
    case PackError::InputOpen:
        title = zh ? L"无法读取源文件" : L"Cannot read a source file";
        sub = detail;
        break;
    case PackError::ReadFailed:
        title = zh ? L"读取源文件失败" : L"Failed to read a source file";
        sub = detail;
        break;
    case PackError::WriteFailed:
        title = zh ? L"写入输出文件失败" : L"Failed to write the output file";
        sub = detail;
        break;
    case PackError::CompressFailed:
        title = zh ? L"压缩失败" : L"Compression failed";
        sub = detail;
        break;
    case PackError::ResourcePatch:
        title = zh ? L"无法写入图标与版本信息" : L"Cannot write the icon and version info";
        sub = detail;
        break;
    case PackError::RenameFailed:
        title = zh ? L"无法保存输出文件" : L"Cannot save the output file";
        sub = (zh ? L"文件可能正在运行或没有写入权限：" : L"The file may be in use or write-protected: ") + detail;
        break;
    default:
        title = zh ? L"打包失败" : L"Build failed";
        sub = detail.empty() ? (zh ? L"发生未知错误。" : L"An unknown error occurred.") : detail;
        break;
    }
}

void FinishBuild(BuilderApp& app, const PackResult& res) {
    if (app.thread) { WaitForSingleObject(app.thread, INFINITE); CloseHandle(app.thread); app.thread = nullptr; }
    app.cancelRequested = false;
    SetControlsEnabled(app, true);
    if (res.ok()) {
        app.state = State::Done;
        app.lastResult = res;
        app.lastBuiltOutput = app.job.output_file;
        app.statusColor = kSuccess;
        BuildButtons(app);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }
    app.state = State::Idle;
    if (res.canceled()) {
        SetStatus(app, T(L"已取消打包", L"Build canceled"), T(L"未生成输出文件。", L"No output file was created."), kTextMuted);
    } else {
        std::wstring title, sub;
        LocalizedPackError(app, res.error, res.detail, title, sub);
        SetStatus(app, title, sub, kDanger);
        MessageBeep(MB_ICONWARNING);
    }
    BuildButtons(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

// Turns what the user typed into a launcher path relative to the source folder, or false when it
// cannot name a file in there. Both launcher rows go through this: a dual package has two of them,
// and neither may be taken on trust just because the other one checked out.
bool CleanLauncherPath(const std::wstring& input, const std::wstring& sourceDir, std::wstring& out) {
    std::wstring p = input;
    for (auto& c : p) if (c == L'/') c = L'\\';
    while (p.rfind(L".\\", 0) == 0) p = p.substr(2);
    // Absolute paths and ".." are refused: the stub resolves this against the folder it just
    // extracted into, so anything that escapes it would break on a machine where it is elsewhere.
    bool safe = !p.empty() && p[0] != L'\\' && !(p.size() >= 2 && p[1] == L':');
    size_t i = 0;
    while (safe && i < p.size()) {
        size_t j = p.find(L'\\', i);
        std::wstring part = p.substr(i, j == std::wstring::npos ? std::wstring::npos : j - i);
        if (part == L"..") safe = false;
        if (j == std::wstring::npos) break;
        i = j + 1;
    }
    const std::wstring full = JoinPath(sourceDir, p);
    if (!safe || !PathExists(full) || IsDirectory(full)) return false;
    out = p;
    return true;
}

void StartBuild(BuilderApp& app) {
    if (app.state == State::Building) return;
    app.state = State::Idle;
    BuildButtons(app);

    // Refresh source stats first
    if (app.sourceDir.empty() || !IsDirectory(app.sourceDir)) {
        SetStatus(app, T(L"请选择源文件夹", L"Choose a source folder"),
                  T(L"拖入一个文件夹，或点击上方区域浏览选择。", L"Drop a folder above, or click the area to browse."), kDanger);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }
    FolderStats st;
    std::wstring scanErr;
    if (!ScanFolder(app.sourceDir, st, scanErr)) {
        SetStatus(app, T(L"无法读取源文件夹", L"Cannot read the source folder"), scanErr, kDanger);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }
    app.stats = st;
    if (st.files == 0) {
        SetStatus(app, T(L"源文件夹为空", L"The source folder is empty"),
                  T(L"源文件夹中没有可打包的文件。", L"There are no files to package in the source folder."), kDanger);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }

    std::wstring output = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_OUTPUT)));
    if (output.empty()) {
        SetStatus(app, T(L"请设置输出文件", L"Choose an output file"),
                  T(L"请填写或选择生成的单文件保存位置。", L"Specify where the single-file EXE should be saved."), kDanger);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }
    output = EnsureExtension(output, L".exe");
    SetEditText(app, ID_EDIT_OUTPUT, output);
    output = NormalizePath(output);
    if (IsPathInside(output, app.sourceDir)) {
        SetStatus(app, T(L"输出位置无效", L"Invalid output location"),
                  T(L"输出文件不能放在源文件夹内，请选择其他位置。", L"The output file cannot be placed inside the source folder. Choose another location."), kDanger);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }

    std::wstring target = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_TARGET)));
    if (!target.empty()) {
        for (wchar_t c : target) {
            if (c == L'<' || c == L'>' || c == L'|' || c == L'"' || c == L'?' || c == L'*') {
                SetStatus(app, T(L"释放路径无效", L"Invalid extraction path"),
                          T(L"释放路径包含不能用于文件夹名称的字符。", L"The extraction path contains characters that are not valid in a folder path."), kDanger);
                InvalidateRect(app.hwnd, nullptr, FALSE);
                return;
            }
        }
    }

    std::wstring runPath, runArgs, runPath64;
    if (app.runChecked) {
        const std::wstring typed = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_RUN)));
        if (typed.empty()) {
            SetStatus(app, T(L"请选择要运行的程序", L"Choose a program to launch"),
                      T(L"已勾选“释放完成后自动运行程序”，请填写程序路径，或取消勾选。", L"Auto-run is enabled: enter a program path, or clear the checkbox."), kDanger);
            InvalidateRect(app.hwnd, nullptr, FALSE);
            return;
        }
        if (!CleanLauncherPath(typed, app.sourceDir, runPath)) {
            SetStatus(app, T(L"启动程序无效", L"Invalid launcher"),
                      T(L"找不到要运行的程序，请确认它位于源文件夹内：", L"The program was not found inside the source folder: ") + typed, kDanger);
            InvalidateRect(app.hwnd, nullptr, FALSE);
            return;
        }
        if (app.arch == Arch::Dual) {
            const std::wstring typed64 = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_RUN64)));
            if (typed64.empty()) {
                SetStatus(app, T(L"请选择 64 位程序", L"Choose the 64-bit program"),
                          T(L"双架构包需要两个启动程序：请填写 64 位 Windows 上要运行的那一份。",
                            L"A dual package needs two launchers: enter the one for 64-bit Windows."), kDanger);
                InvalidateRect(app.hwnd, nullptr, FALSE);
                return;
            }
            if (!CleanLauncherPath(typed64, app.sourceDir, runPath64)) {
                SetStatus(app, T(L"64 位程序无效", L"Invalid 64-bit launcher"),
                          T(L"找不到 64 位启动程序，请确认它位于源文件夹内：",
                            L"The 64-bit program was not found inside the source folder: ") + typed64, kDanger);
                InvalidateRect(app.hwnd, nullptr, FALSE);
                return;
            }
            if (IEquals(runPath64, runPath)) {
                // Not a warning but a stop: two identical launchers mean the dual package carries
                // the same file twice and behaves exactly like "32-bit only" while being larger.
                SetStatus(app, T(L"两个启动程序相同", L"Both launchers are the same file"),
                          T(L"32 位与 64 位填了同一个文件。只有一个程序时，请改选“仅 32 位”或“仅 64 位”。",
                            L"The 32-bit and 64-bit rows point at the same file. If there is only one program, choose 32-bit only or 64-bit only."), kDanger);
                InvalidateRect(app.hwnd, nullptr, FALSE);
                return;
            }
        }
        runArgs = GetEditText(GetDlgItem(app.hwnd, ID_EDIT_ARGS));
    }

    // A dual package is built from the 32-bit stub on purpose: that is the only header both
    // Windows families can start, and the 64-bit launcher is picked at run time instead.
    const std::vector<uint8_t>& stubBytes = app.arch == Arch::X64 ? app.stub : app.stub32;
    if (stubBytes.empty()) {
        SetStatus(app, T(L"内部错误", L"Internal error"),
                  app.arch == Arch::X64
                      ? T(L"缺少内置的 64 位释放模块，请使用完整的 FolderPack.exe。",
                          L"The built-in 64-bit extractor stub is missing. Use the complete FolderPack.exe.")
                      : T(L"缺少内置的 32 位释放模块，请使用完整的 FolderPack.exe。",
                          L"The built-in 32-bit extractor stub is missing. Use the complete FolderPack.exe."), kDanger);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        return;
    }

    if (PathExists(output) && !IEquals(output, app.lastBuiltOutput)) {
        std::wstring msg = FormatStr(T(L"输出文件已存在：\n%s\n\n是否覆盖？", L"The output file already exists:\n%s\n\nOverwrite it?"), output.c_str());
        if (!ConfirmBox(app, T(L"确认覆盖", L"Confirm overwrite"), msg, T(L"覆盖", L"Overwrite"),
                        T(L"取消", L"Cancel"), true)) {
            return;
        }
    }

    app.job = PackOptions();
    app.job.source_dir = app.sourceDir;
    app.job.output_file = output;
    app.job.target_dir = target;
    app.job.run_path = runPath;
    app.job.run_args = runArgs;
    app.job.arch = app.arch;
    app.job.run_path_x64 = runPath64;
    app.job.package_name = FileStem(output);
    app.job.compression = app.level;
    // Empty means "inherit from run_path", which PackBuild resolves; a wrong path is reported as
    // PackError::InvalidIcon / InvalidVersion with the offending file in the detail.
    app.job.icon_file = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_ICON)));
    app.job.version_source = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_VERSION)));
    app.job.package_name_en = Trim(GetEditText(GetDlgItem(app.hwnd, ID_EDIT_NAME_EN)));
    // Extraction behaviour. PackBuild turns each of these into one ConfigHead flag, and clears the
    // ones that make no sense without a launcher on its own, so passing them straight through is safe.
    app.job.overwrite = app.opts.overwrite;
    app.job.hide_files = app.opts.hide_files;
    app.job.hide_dir = app.opts.hide_dir;
    app.job.delete_after_run = app.opts.delete_after_run;
    app.job.silent = app.opts.silent;
    app.job.desktop_shortcut = app.opts.desktop_shortcut;
    app.job.start_menu_shortcut = app.opts.start_menu_shortcut;
    app.job.request_admin = app.opts.request_admin;

    app.state = State::Building;
    app.cancel.store(false);
    app.cancelRequested = false;
    app.permille = 0;
    app.filesDone = 0;
    app.filesTotal = st.files;
    app.rawDone = 0;
    app.rawTotal = st.bytes;
    app.currentFile.clear();
    app.lastPostTick = 0;
    app.hoverBtn = 0;
    app.pressedBtn = 0;
    SetControlsEnabled(app, false);
    BuildButtons(app);
    app.thread = CreateThread(nullptr, 0, BuildThread, &app, 0, nullptr);
    if (!app.thread) {
        app.state = State::Idle;
        SetControlsEnabled(app, true);
        SetStatus(app, T(L"打包失败", L"Build failed"), T(L"无法创建打包线程。", L"Could not start the build worker."), kDanger);
        BuildButtons(app);
    }
    // The normalized output path (extension added) and the validated launcher are what the user
    // will expect to see next time, so let the state file catch up with them.
    ScheduleSave(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void RequestCancelBuild(BuilderApp& app) {
    if (app.state != State::Building || app.cancelRequested) return;
    app.cancel.store(true);
    app.cancelRequested = true;
    BuildButtons(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void OpenBuiltFolder(BuilderApp& app) {
    if (app.lastBuiltOutput.empty()) return;
    std::wstring dir = DirName(app.lastBuiltOutput);
    if (IsDirectory(dir)) ShellExecuteW(app.hwnd, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void RunBuiltPackage(BuilderApp& app) {
    if (app.lastBuiltOutput.empty()) return;
    std::wstring dir = DirName(app.lastBuiltOutput);
    HINSTANCE r = ShellExecuteW(app.hwnd, L"open", app.lastBuiltOutput.c_str(), nullptr, dir.c_str(), SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32) {
        NoticeBox(app, T(L"无法运行单文件", L"Cannot run the package"),
                  FormatStr(T(L"无法运行生成的单文件：\n%s", L"Cannot run the generated package:\n%s"),
                            app.lastBuiltOutput.c_str()));
    }
}

void OnButton(BuilderApp& app, int id) {
    switch (id) {
    case 1: StartBuild(app); break;
    case 2: PostMessageW(app.hwnd, WM_CLOSE, 0, 0); break;
    case 3: RequestCancelBuild(app); break;
    case 4: OpenBuiltFolder(app); break;
    case 5: RunBuiltPackage(app); break;
    // Straight into another build: StartBuild re-scans the source folder, so files edited after the
    // last run are picked up, and the output path is unchanged, so it overwrites without a prompt.
    case 6: StartBuild(app); break;
    case ID_BTN_ABOUT: SetAboutOpen(app, true); break;
    case ID_BTN_ABOUT_CLOSE: SetAboutOpen(app, false); break;
    case ID_BTN_ABOUT_COPY:
        // Relabel rather than toast: the card has no room for a message line, and the button is
        // exactly where the user's eye already is after clicking it.
        app.aboutCopied = CopyToClipboard(app.hwnd, AboutText());
        BuildAboutButtons(app);
        InvalidateRect(app.hwnd, nullptr, FALSE);
        break;
    }
}

// ---------------------------------------------------------------------------
// Painting
// ---------------------------------------------------------------------------

void DrawButton(Graphics& g, BuilderApp& app, const Btn& b) {
    const bool hover = app.hoverBtn == b.id;
    const bool pressed = app.pressedBtn == b.id && hover;
    RectF r = b.rect;
    const float rad = 10.0f;
    Font* font = b.kind == BtnKind::Primary ? app.fonts.primary : app.fonts.button;

    if (b.kind == BtnKind::Primary) {
        // Solid ink, pressed state sinks one pixel: the same treatment a printed button gets, and
        // it keeps the footer calm instead of lighting it up with a gradient.
        SolidBrush fb(pressed ? kInkPressed : (hover ? kInkHover : kInk));
        FillRoundRect(g, r.X, r.Y + (pressed ? 1.0f : 0.0f), r.Width, r.Height, rad, fb);
    } else {
        Color fill = pressed ? Color(255, 236, 240, 247) : (hover ? Color(255, 248, 250, 252) : kWhite);
        SolidBrush fb(fill);
        FillRoundRect(g, r.X, r.Y + (pressed ? 1.0f : 0.0f), r.Width, r.Height, rad, fb);
        Pen border(hover ? Color(255, 180, 193, 214) : kBorderStrong, 1.0f);
        DrawRoundRect(g, r.X + 0.5f, r.Y + 0.5f + (pressed ? 1.0f : 0.0f), r.Width - 1.0f, r.Height - 1.0f, rad, border);
    }

    Color fg = b.kind == BtnKind::Primary ? kWhite : Color(255, 52, 64, 84);
    float iconSize = 16.0f, gapIcon = 7.0f;
    StringFormat mf(StringFormat::GenericTypographic());
    RectF measured;
    g.MeasureString(b.text.c_str(), (INT)b.text.size(), font, PointF(0, 0), &mf, &measured);
    float tw = measured.Width;
    bool hasIcon = b.icon != BtnIcon::None;
    float groupW = tw + (hasIcon ? iconSize + gapIcon : 0.0f);
    float sx = r.X + (r.Width - groupW) / 2.0f;
    float cy = r.Y + r.Height / 2.0f + (pressed ? 1.0f : 0.0f);

    if (hasIcon) {
        RectF ir(sx, cy - iconSize / 2.0f, iconSize, iconSize);
        if (b.icon == BtnIcon::Play) DrawPlayGlyph(g, ir, fg);
        else if (b.icon == BtnIcon::FolderOpen) DrawFolderOpenGlyph(g, ir, fg);
        else if (b.icon == BtnIcon::Close) DrawCloseGlyph(g, ir, fg);
        else if (b.icon == BtnIcon::Refresh) DrawRefreshGlyph(g, ir, fg);
        sx += iconSize + gapIcon;
    }
    DrawText(g, b.text, sx - 1.0f, r.Y + (pressed ? 1.0f : 0.0f), tw + 14.0f, r.Height, font, fg, HAlign::Left, VAlign::Middle);
}

void DrawPillButton(Graphics& g, BuilderApp& app, const RectF& r, const std::wstring& text, bool hover, bool disabled = false) {
    // A disabled pill must not react to the pointer either, otherwise the hover highlight promises
    // an action that the click handler will refuse.
    if (disabled) hover = false;
    SolidBrush fill(disabled ? Color(255, 250, 251, 253) : (hover ? kAccentSoft : kWhite));
    FillRoundRect(g, r.X, r.Y, r.Width, r.Height, 9.0f, fill);
    Pen border(disabled ? Color(255, 233, 237, 243) : (hover ? kAccent : kBorderStrong), 1.0f);
    DrawRoundRect(g, r.X + 0.5f, r.Y + 0.5f, r.Width - 1.0f, r.Height - 1.0f, 9.0f, border);
    DrawText(g, text, r.X, r.Y, r.Width, r.Height, app.fonts.small,
             disabled ? kTextMuted : (hover ? kAccent : kTextSecondary), HAlign::Center, VAlign::Middle, true);
}

void DrawField(Graphics& g, BuilderApp& app, const RectF& field, HWND edit, bool disabled) {
    (void)app;
    bool focused = edit && GetFocus() == edit && !disabled;
    SolidBrush fill(disabled ? Color(255, 247, 249, 251) : kWhite);
    FillRoundRect(g, field.X, field.Y, field.Width, field.Height, 9.0f, fill);
    if (focused) {
        Pen glow(WithAlpha(kAccent, 38), 3.5f);
        DrawRoundRect(g, field.X + 0.5f, field.Y + 0.5f, field.Width - 1.0f, field.Height - 1.0f, 9.0f, glow);
        Pen border(kAccent, 1.5f);
        DrawRoundRect(g, field.X + 0.5f, field.Y + 0.5f, field.Width - 1.0f, field.Height - 1.0f, 9.0f, border);
    } else {
        Pen border(disabled ? Color(255, 228, 232, 240) : kBorderStrong, 1.0f);
        DrawRoundRect(g, field.X + 0.5f, field.Y + 0.5f, field.Width - 1.0f, field.Height - 1.0f, 9.0f, border);
    }
}

void DrawCheckbox(Graphics& g, BuilderApp& app, const RectF& box, bool checked, bool hover, bool disabled) {
    (void)app;
    if (checked) {
        SolidBrush br(disabled ? Color(255, 214, 178, 158) : (hover ? kAccentHover : kAccent));
        FillRoundRect(g, box.X, box.Y, box.Width, box.Height, 5.0f, br);
        Pen p(kWhite, 2.1f);
        p.SetStartCap(LineCapRound); p.SetEndCap(LineCapRound); p.SetLineJoin(LineJoinRound);
        PointF pts[3] = { {box.X + 5.0f, box.Y + 10.3f}, {box.X + 8.5f, box.Y + 13.8f}, {box.X + 15.2f, box.Y + 6.6f} };
        g.DrawLines(&p, pts, 3);
    } else {
        SolidBrush fill(disabled ? Color(255, 248, 250, 252) : kWhite);
        FillRoundRect(g, box.X, box.Y, box.Width, box.Height, 5.0f, fill);
        Pen border(disabled ? kBorder : (hover ? kAccent : Color(255, 190, 201, 217)), 1.5f);
        DrawRoundRect(g, box.X + 0.5f, box.Y + 0.5f, box.Width - 1.0f, box.Height - 1.0f, 5.0f, border);
    }
}

void DrawChevronDown(Graphics& g, float cx, float cy, float w, float h, const Color& color, float thickness = 1.8f) {
    Pen p(color, thickness);
    p.SetStartCap(LineCapRound);
    p.SetEndCap(LineCapRound);
    p.SetLineJoin(LineJoinRound);
    PointF pts[3] = { {cx - w / 2.0f, cy - h / 2.0f}, {cx, cy + h / 2.0f}, {cx + w / 2.0f, cy - h / 2.0f} };
    g.DrawLines(&p, pts, 3);
}

void DrawCard(Graphics& g, const RectF& r, float radius = 14.0f) {
    DrawSoftShadow(g, r.X, r.Y, r.Width, r.Height, radius, 7, 10);
    SolidBrush fill(kCard);
    FillRoundRect(g, r.X, r.Y, r.Width, r.Height, radius, fill);
    Pen border(kBorder, 1.0f);
    DrawRoundRect(g, r.X + 0.5f, r.Y + 0.5f, r.Width - 1.0f, r.Height - 1.0f, radius, border);
}

// Width of one line in `font`. Needed wherever a fixed-position element has to follow a title whose
// length depends on the language, which a hard-coded offset cannot survive.
float TextW(Graphics& g, const std::wstring& s, Font* f) {
    StringFormat mf(StringFormat::GenericTypographic());
    RectF box;
    g.MeasureString(s.c_str(), (INT)s.size(), f, PointF(0.0f, 0.0f), &mf, &box);
    return box.Width;
}

// The About card: a scrim plus one panel. Drawn after everything else so that nothing painted
// earlier can show through it.
void DrawAboutCard(Graphics& g, BuilderApp& app) {
    const float Wf = (float)kW, Hf = app.winH;
    SolidBrush scrim(Color(122, 15, 23, 42));
    g.FillRectangle(&scrim, 0.0f, 0.0f, Wf, Hf);

    const RectF card = AboutCardRect(app.winH);
    DrawSoftShadow(g, card.X, card.Y + 4.0f, card.Width, card.Height, 18.0f, 16, 46);
    SolidBrush fill(kCard);
    FillRoundRect(g, card.X, card.Y, card.Width, card.Height, 18.0f, fill);
    Pen border(kBorder, 1.0f);
    DrawRoundRect(g, card.X + 0.5f, card.Y + 0.5f, card.Width - 1.0f, card.Height - 1.0f, 18.0f, border);

    // Same mark as the header: the card should look like it belongs to the window behind it.
    DrawBrandMark(g, RectF(card.X + 24.0f, card.Y + 22.0f, 44.0f, 44.0f));
    DrawText(g, L"FolderPack", card.X + 82.0f, card.Y + 20.0f, 320.0f, 30.0f, app.fonts.brand, kText, HAlign::Left, VAlign::Middle);
    const std::wstring sub = FormatStr(T(L"文件夹单文件打包器  ·  版本 %s", L"Single-file package builder  ·  version %s"), FPK_VERSION_W4);
    DrawText(g, sub, card.X + 82.0f, card.Y + 50.0f, 460.0f, 20.0f, app.fonts.small, kTextMuted, HAlign::Left, VAlign::Middle, true);

    SolidBrush rule(kBorder);
    g.FillRectangle(&rule, card.X + 24.0f, card.Y + 92.0f, card.Width - 48.0f, 1.0f);

    struct Row {
        const wchar_t* zh;
        const wchar_t* en;
        std::wstring value;
    };
    const Row rows[] = {
        { L"版本",     L"Version",        FPK_VERSION_W4 },
        { L"架构",     L"Architecture",   BuildArch() },
        { L"归档格式", L"Archive format", FormatStr(L"FPK1  ·  v%d", (int)kFormatVersion) },
        { L"压缩算法", L"Compression",    T(L"LZMA 固实压缩", L"LZMA, solid") },
        // "x64" here would read as "the packages are 64-bit only", which stopped being true once the
        // architecture selector landed. Say which thing is 64-bit and what the output can be.
        { L"运行环境", L"Requires",       T(L"Windows 7 及以上  ·  成品支持 32 / 64 位",
                                            L"Windows 7 or later  ·  output x86 or x64") },
    };
    float y = card.Y + 112.0f;
    // Values stop short of the QR panel instead of running the full card width.
    const float valueW = AboutQrPanel(app.winH).X - 16.0f - (card.X + 148.0f);
    for (const Row& r : rows) {
        DrawText(g, T(r.zh, r.en), card.X + 26.0f, y, 116.0f, 24.0f, app.fonts.small, kTextMuted, HAlign::Left, VAlign::Middle, true);
        DrawText(g, r.value, card.X + 148.0f, y, valueW, 24.0f, app.fonts.small, kText, HAlign::Left, VAlign::Middle, true);
        y += 30.0f;
    }

    // The publisher's WeChat account: scan the code, or search the name. The name stays Chinese on
    // an English UI as well, because that is the string WeChat's search needs.
    const RectF qr = AboutQrPanel(app.winH);
    SolidBrush panelBrush(kWhite);
    FillRoundRect(g, qr.X, qr.Y, qr.Width, qr.Height, 12.0f, panelBrush);
    Pen panelBorder(kBorderStrong, 1.0f);
    DrawRoundRect(g, qr.X + 0.5f, qr.Y + 0.5f, qr.Width - 1.0f, qr.Height - 1.0f, 12.0f, panelBorder);
    if (Bitmap* img = LoadQrImage()) {
        const float inset = 6.0f;
        const RectF pic(qr.X + inset, qr.Y + inset, qr.Width - inset * 2.0f, qr.Height - inset * 2.0f);
        GraphicsState state = g.Save();
        g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
        g.DrawImage(img, RectF(pic.X, pic.Y, pic.Width, pic.Height));
        g.Restore(state);
    }
    const RectF cap = AboutQrCaption(app.winH);
    // Tinted ember rather than WeChat's own green: the green was the only third hue in the whole
    // product and, as a solid fill, it out-shouted the mark in the corner. The wording already says
    // WeChat, and the code's own frame was removed for the same reason. No outline and no full
    // width - a bordered bar that wide reads as a button, and this one cannot be clicked.
    const std::wstring capText = T(L"微信搜一搜  ·  星火智运维", L"WeChat  ·  星火智运维");
    const float capW = TextW(g, capText, app.fonts.tiny) + 32.0f;
    const float capX = cap.X + (cap.Width - capW) / 2.0f;
    SolidBrush capBrush(kAccentSoft);
    FillRoundRect(g, capX, cap.Y, capW, cap.Height, 14.0f, capBrush);
    DrawText(g, capText, capX, cap.Y + 1.0f, capW, cap.Height - 1.0f,
             app.fonts.tiny, kAccent, HAlign::Center, VAlign::Middle, true);

    DrawText(g, T(L"Copyright (C) 2026  ·  微信公众号：星火智运维", L"Copyright (C) 2026  ·  WeChat official account: 星火智运维"),
             card.X + 26.0f, card.Y + card.Height - 44.0f, 480.0f, 32.0f, app.fonts.tiny, kTextMuted, HAlign::Left, VAlign::Middle, true);

    for (auto& b : app.aboutButtons) DrawButton(g, app, b);
}

// ---------------------------------------------------------------------------
// Preset bar & panels
// ---------------------------------------------------------------------------

// The preset bar: a selector that opens the list of saved presets, plus save and delete. The
// selector doubles as the status line of the bar - it shows the active preset name, or says that
// the settings are unsaved, and appends "modified" once anything differs from the saved copy.
void PaintSchemeBar(Graphics& g, BuilderApp& app, const Layout& l) {
    DrawCard(g, l.schemeCard, 12.0f);
    const bool dis = app.state == State::Building;
    DrawText(g, T(L"方案", L"Preset"), 44, l.schemeCard.Y, 84, l.schemeCard.Height, app.fonts.body, kTextSecondary,
             HAlign::Left, VAlign::Middle);

    const bool hov = app.hoverBtn == ID_BTN_SCHEME_MENU && !dis;
    SolidBrush sf(dis ? Color(255, 247, 249, 251) : kWhite);
    FillRoundRect(g, l.schemeField.X, l.schemeField.Y, l.schemeField.Width, l.schemeField.Height, 9.0f, sf);
    Pen sb(hov ? kAccent : (dis ? Color(255, 228, 232, 240) : kBorderStrong), 1.0f);
    DrawRoundRect(g, l.schemeField.X + 0.5f, l.schemeField.Y + 0.5f, l.schemeField.Width - 1.0f,
                  l.schemeField.Height - 1.0f, 9.0f, sb);
    DrawChevronDown(g, l.schemeField.X + l.schemeField.Width - 18.0f,
                    l.schemeField.Y + l.schemeField.Height / 2.0f, 10.0f, 5.0f,
                    dis ? kTextMuted : (hov ? kAccent : kTextSecondary));

    const float tx = l.schemeField.X + 14.0f;
    const float maxW = l.schemeField.Width - 48.0f;
    if (app.currentScheme.empty()) {
        DrawText(g, T(L"未保存的方案 · 设置会自动记住", L"Unsaved preset · settings are remembered"), tx,
                 l.schemeField.Y, maxW, l.schemeField.Height, app.fonts.body, kTextMuted, HAlign::Left,
                 VAlign::Middle, true);
    } else {
        // The "modified" tag is right-aligned against the field's text edge and the name gets the
        // rest, so a long name ellipsizes on its own instead of running into the tag. (Measuring
        // the name to place the tag would not be reliable: GDI+ measures narrower than it draws.)
        const bool dirty = SchemeDirty(app);
        const std::wstring tag = T(L"· 已修改", L"· modified");
        const float tagW = dirty ? TextW(g, tag, app.fonts.small) + 14.0f : 0.0f;
        DrawText(g, app.currentScheme, tx, l.schemeField.Y, maxW - tagW, l.schemeField.Height, app.fonts.body,
                 kText, HAlign::Left, VAlign::Middle, true);
        if (dirty) {
            DrawText(g, tag, tx, l.schemeField.Y, maxW, l.schemeField.Height, app.fonts.small, kTextMuted,
                     HAlign::Right, VAlign::Middle, true);
        }
    }
    DrawPillButton(g, app, l.btnSchemeSave, T(L"保存方案…", L"Save…"), app.hoverBtn == ID_BTN_SCHEME_SAVE, dis);
    DrawPillButton(g, app, l.btnSchemeDelete, T(L"删除", L"Delete"), app.hoverBtn == ID_BTN_SCHEME_DELETE,
                   dis || app.currentScheme.empty());
}

// Panel 0: compression level.
void PaintCompressionPanel(Graphics& g, BuilderApp& app, const Layout& l) {
    const bool compDisabled = app.state == State::Building;
    const wchar_t* names[3] = { T(L"快速", L"Fast"), T(L"标准", L"Standard"), T(L"最大", L"Maximum") };
    const Compression levels[3] = { Compression::Fast, Compression::Standard, Compression::Maximum };
    RectF s = l.seg;
    float segW = (s.Width - 8.0f) / 3.0f;
    SolidBrush trackFill(compDisabled ? Color(255, 246, 248, 252) : Color(255, 240, 243, 249));
    FillRoundRect(g, s.X, s.Y, s.Width, s.Height, 9.0f, trackFill);
    Pen trackBorder(Color(255, 228, 233, 242), 1.0f);
    DrawRoundRect(g, s.X + 0.5f, s.Y + 0.5f, s.Width - 1.0f, s.Height - 1.0f, 9.0f, trackBorder);
    for (int i = 0; i < 3; ++i) {
        RectF cell(s.X + 4.0f + segW * i, s.Y + 4.0f, segW, s.Height - 8.0f);
        bool sel = app.level == levels[i];
        bool hov = app.hoverBtn == ID_SEG_FAST + i && !compDisabled;
        if (sel) {
            DrawSoftShadow(g, cell.X, cell.Y, cell.Width, cell.Height, 7.0f, 3, compDisabled ? 6 : 18);
            SolidBrush sb(compDisabled ? Color(255, 238, 241, 247) : kWhite);
            FillRoundRect(g, cell.X, cell.Y, cell.Width, cell.Height, 7.0f, sb);
            Pen bp(kAccentBorder, 1.0f);
            DrawRoundRect(g, cell.X + 0.5f, cell.Y + 0.5f, cell.Width - 1.0f, cell.Height - 1.0f, 7.0f, bp);
        } else if (hov) {
            SolidBrush hb(Color(110, 255, 255, 255));
            FillRoundRect(g, cell.X, cell.Y, cell.Width, cell.Height, 7.0f, hb);
        }
        DrawText(g, names[i], cell.X, cell.Y, cell.Width, cell.Height,
                 sel ? app.fonts.bodyBold : app.fonts.body,
                 compDisabled ? kTextMuted : (sel ? kAccent : kTextSecondary), HAlign::Center, VAlign::Middle);
    }

    std::wstring desc;
    if (app.level == Compression::Fast) {
        desc = T(L"deflate 压缩：打包最快、内存最省，体积比标准大约 25%–33%。",
                 L"deflate — fastest build, lowest memory; about 25-33% larger than Standard.");
    } else if (app.level == Compression::Maximum) {
        desc = T(L"32 MB 字典 + 深搜索：只再小一点点（通常不到 1%），耗时约 1.5–2 倍。",
                 L"32 MB dictionary, deep search: a hair smaller (usually under 1%), 1.5-2x slower.");
    } else {
        desc = T(L"LZMA 固实流 + x86 过滤器：比快速档小 25%–33%，推荐。",
                 L"LZMA solid stream + x86 filter: 25-33% smaller than Fast. Recommended.");
    }
    DrawText(g, desc, l.segDesc.X, l.segDesc.Y, l.segDesc.Width, l.segDesc.Height, app.fonts.small, kTextSecondary,
             HAlign::Left, VAlign::Middle, true);
    DrawText(g, T(L"EXE / DLL 自动启用 x86 过滤器 · 快速档为 deflate 分文件压缩，标准与最大为 LZMA 固实压缩",
                  L"EXE / DLL get the x86 filter · Fast uses per-file deflate; Standard and Maximum use a solid LZMA stream"),
             l.compNote.X, l.compNote.Y, l.compNote.Width, l.compNote.Height, app.fonts.tiny, kTextMuted, HAlign::Left,
             VAlign::Middle, true);

    // The panel area is shared by all five tabs at a fixed height, so this primer fills the rest:
    // the same facts the README carries, kept next to the switch that they explain.
    const float py = l.panel.Y;
    Pen primerDiv(Color(255, 236, 240, 246), 1.0f);
    g.DrawLine(&primerDiv, 44.0f, py + 86.5f, 936.0f, py + 86.5f);
    struct PrimerRow { const wchar_t* title; const wchar_t* desc; };
    const PrimerRow rows[3] = {
        { T(L"固实压缩", L"Solid stream"),
          T(L"所有文件合并为一条数据流一起压缩，文件之间的重复内容只存一份，内容越相近压缩率越高。",
            L"All files are compressed together as one stream; repeated content across files is stored only once."),
        },
        { T(L"完整性保障", L"Integrity"),
          T(L"三级 CRC 校验；保留原始修改时间与属性，包尾附加签名证书表后仍可正常解包。",
            L"Three-level CRC checks; timestamps and attributes survive, and the package still unpacks with a signature appended."),
        },
        { T(L"体积预期", L"Size estimate"),
          T(L"安装包、媒体等已压缩内容收益最小；源代码、文档、文本数据收益最大。以实际打包结果为准。",
            L"Already-compressed content (installers, media) shrinks least; code and documents shrink most. The build result is authoritative."),
        },
    };
    for (int i = 0; i < 3; ++i) {
        const float y = py + 102.0f + 32.0f * (float)i;
        DrawText(g, rows[i].title, 44.0f, y, 96.0f, 26.0f, app.fonts.small, kText, HAlign::Left, VAlign::Middle);
        DrawText(g, rows[i].desc, 152.0f, y, 936.0f - 152.0f, 26.0f, app.fonts.tiny, kTextMuted, HAlign::Left,
                 VAlign::Middle, true);
    }
}

// Panel 1: extraction folder, launcher, arguments.
void PaintLaunchPanel(Graphics& g, BuilderApp& app, const Layout& l) {
    const bool dis = app.state == State::Building;

    // Row 1: target
    DrawText(g, T(L"释放到", L"Extract to"), 44, l.fieldTarget.Y + 6, 84, 24, app.fonts.body, kTextSecondary,
             HAlign::Left, VAlign::Middle);
    DrawField(g, app, l.fieldTarget, app.edits[1].hwnd, dis);
    {
        // The chevron that opens the list of common destinations sits inside the field's outline,
        // so tinting it means clipping to the same rounded rect the border is drawn on.
        const bool hov = app.hoverBtn == ID_BTN_TARGET_MENU;
        const RectF a = l.btnTargetMenu;
        GraphicsPath clip;
        AddRoundRect(clip, l.fieldTarget.X + 1.0f, l.fieldTarget.Y + 1.0f,
                     l.fieldTarget.Width - 2.0f, l.fieldTarget.Height - 2.0f, 8.0f);
        g.SetClip(&clip);
        if (!dis && hov) {
            SolidBrush hb(kAccentSoft);
            g.FillRectangle(&hb, a.X, a.Y, a.Width, a.Height);
        }
        Pen sep(Color(255, 232, 237, 245), 1.0f);
        g.DrawLine(&sep, a.X + 0.5f, a.Y + 7.0f, a.X + 0.5f, a.Y + a.Height - 7.0f);
        g.ResetClip();
        DrawChevronDown(g, a.X + a.Width / 2.0f, a.Y + a.Height / 2.0f, 10.0f, 5.0f,
                        dis ? kTextMuted : (hov ? kAccent : kTextSecondary));
    }
    DrawPillButton(g, app, l.btnTarget, T(L"浏览…", L"Browse…"), app.hoverBtn == 103, dis);
    DrawText(g, T(L"点右侧箭头从常用位置选择，也可直接输入路径或环境变量（如 %LOCALAPPDATA%）",
                  L"Pick a common location from the arrow on the right, or type a path with environment variables"),
             132, l.fieldTarget.Y + 40, 804, 18, app.fonts.tiny, kTextMuted, HAlign::Left, VAlign::Middle, true);

    // Divider
    Pen div(Color(255, 236, 240, 246), 1.0f);
    g.DrawLine(&div, 44.0f, l.panel.Y + 82.5f, 936.0f, l.panel.Y + 82.5f);

    // Row 2: checkbox
    const bool chkHover = app.hoverBtn == 106;
    DrawCheckbox(g, app, l.chkBox, app.runChecked, chkHover, dis);
    DrawText(g, T(L"释放完成后自动运行程序", L"Run a program after extraction"), 74, l.chkBox.Y - 4, 420, 28,
             app.fonts.bodyBold, dis ? kTextMuted : kText, HAlign::Left, VAlign::Middle, true);
    DrawText(g, T(L"程序需在源文件夹内", L"Must be in the source folder"),
             390, l.chkBox.Y - 4, 546, 28, app.fonts.small, kTextMuted, HAlign::Right, VAlign::Middle, true);

    // Row 3: program
    const bool runDisabled = dis || !app.runChecked;
    DrawText(g, T(L"程序", L"Program"), 44, l.fieldRun.Y + 6, 84, 24, app.fonts.body,
             runDisabled ? kTextMuted : kTextSecondary, HAlign::Left, VAlign::Middle);
    DrawField(g, app, l.fieldRun, app.edits[2].hwnd, runDisabled);
    DrawPillButton(g, app, l.btnRun, T(L"选择程序…", L"Choose…"), app.hoverBtn == 104, runDisabled);

    // Row 4: args
    DrawText(g, T(L"启动参数", L"Arguments"), 44, l.fieldArgs.Y + 6, 84, 24, app.fonts.body,
             runDisabled ? kTextMuted : kTextSecondary, HAlign::Left, VAlign::Middle);
    DrawField(g, app, l.fieldArgs, app.edits[3].hwnd, runDisabled);
}

// Panel 2: extraction options. Eight switches, four across and two down. Everything here is
// carried out by the stub on the target machine, so ticking a box changes neither the archive nor
// the build time — only how the finished package behaves when someone opens it.
void PaintOptionsPanel(Graphics& g, BuilderApp& app, const Layout& l) {
    const bool dis = app.state == State::Building;
    for (int i = 0; i < kOptCount; ++i) {
        const bool blocked = OptBlocked(app, i);
        const bool off = dis || blocked;
        const RectF box = OptBoxAt(l, i);
        DrawCheckbox(g, app, box, OptFlag(app, i) && !blocked, app.hoverBtn == ID_OPT_FIRST + i, off);
        DrawText(g, T(kOptSpecs[i].zh, kOptSpecs[i].en), box.X + 28.0f, box.Y - 3.0f, 191.0f, 24.0f,
                 app.fonts.bodyBold, off ? kTextMuted : kText, HAlign::Left, VAlign::Middle, true);
    }
    DrawText(g, T(L"以上选项写入单文件，在目标电脑释放时生效。",
                  L"Baked into the package and applied on the target machine."),
             44.0f, l.panel.Y + 186.0f, 860.0f, 18.0f, app.fonts.tiny, kTextMuted, HAlign::Left, VAlign::Middle, true);
}

// Panel 3: appearance. All three rows are optional overrides for the package EXE itself; empty
// keeps the old behaviour of inheriting them from the program that runs afterwards.
void PaintAppearancePanel(Graphics& g, BuilderApp& app, const Layout& l) {
    const bool dis = app.state == State::Building;

    DrawText(g, T(L"图标", L"Icon"), 44, l.fieldIcon.Y + 6, 84, 24, app.fonts.body,
             dis ? kTextMuted : kTextSecondary, HAlign::Left, VAlign::Middle);
    DrawField(g, app, l.fieldIcon, app.edits[4].hwnd, dis);
    DrawPillButton(g, app, l.btnIcon, T(L"选择…", L"Choose…"), app.hoverBtn == ID_BTN_ICON, dis);

    DrawText(g, T(L"版本信息", L"Version"), 44, l.fieldVersion.Y + 6, 84, 24, app.fonts.body,
             dis ? kTextMuted : kTextSecondary, HAlign::Left, VAlign::Middle);
    DrawField(g, app, l.fieldVersion, app.edits[5].hwnd, dis);
    DrawPillButton(g, app, l.btnVersion, T(L"选择…", L"Choose…"), app.hoverBtn == ID_BTN_VERSION, dis);

    DrawText(g, T(L"英文名", L"Eng. name"), 44, l.fieldNameEn.Y + 6, 84, 24, app.fonts.body,
             dis ? kTextMuted : kTextSecondary, HAlign::Left, VAlign::Middle);
    DrawField(g, app, l.fieldNameEn, app.edits[6].hwnd, dis);

    DrawText(g, T(L"作用于生成的单文件本身，不影响释放出来的内容；留空则沿用运行程序的图标与版本信息。",
                  L"Applies to the package EXE itself, not to what it extracts. Empty fields inherit from the program that runs."),
             44.0f, l.panel.Y + 186.0f, 860.0f, 18.0f, app.fonts.tiny, kTextMuted, HAlign::Left, VAlign::Middle, true);
}

// Panel 4: which Windows the package is meant for. This is the one setting that changes the
// package's own header rather than its payload, so the wording here talks about the finished EXE
// and not about the folder being packed.
void PaintArchPanel(Graphics& g, BuilderApp& app, const Layout& l) {
    const bool dis = app.state == State::Building;
    const wchar_t* names[3] = { T(L"仅 64 位", L"64-bit only"), T(L"仅 32 位", L"32-bit only"),
                                T(L"双架构", L"Dual") };
    const Arch arches[3] = { Arch::X64, Arch::X86, Arch::Dual };

    // Same segmented language as the compression switch: it is the only other "pick one of N"
    // control in the window, and repeating it here is what makes the panel read instantly.
    RectF s = l.segArch;
    DrawText(g, T(L"目标系统", L"Target"), 44, s.Y + 4, 84, 24, app.fonts.body,
             dis ? kTextMuted : kTextSecondary, HAlign::Left, VAlign::Middle);
    const float segW = (s.Width - 8.0f) / 3.0f;
    SolidBrush trackFill(dis ? Color(255, 246, 248, 252) : Color(255, 240, 243, 249));
    FillRoundRect(g, s.X, s.Y, s.Width, s.Height, 9.0f, trackFill);
    Pen trackBorder(Color(255, 228, 233, 242), 1.0f);
    DrawRoundRect(g, s.X + 0.5f, s.Y + 0.5f, s.Width - 1.0f, s.Height - 1.0f, 9.0f, trackBorder);
    for (int i = 0; i < 3; ++i) {
        RectF cell(s.X + 4.0f + segW * (float)i, s.Y + 4.0f, segW, s.Height - 8.0f);
        const bool sel = app.arch == arches[i];
        const bool hov = app.hoverBtn == ID_SEG_ARCH_X64 + i && !dis;
        if (sel) {
            DrawSoftShadow(g, cell.X, cell.Y, cell.Width, cell.Height, 7.0f, 3, dis ? 6 : 18);
            SolidBrush sb(dis ? Color(255, 238, 241, 247) : kWhite);
            FillRoundRect(g, cell.X, cell.Y, cell.Width, cell.Height, 7.0f, sb);
            Pen bp(kAccentBorder, 1.0f);
            DrawRoundRect(g, cell.X + 0.5f, cell.Y + 0.5f, cell.Width - 1.0f, cell.Height - 1.0f, 7.0f, bp);
        } else if (hov) {
            SolidBrush hb(Color(110, 255, 255, 255));
            FillRoundRect(g, cell.X, cell.Y, cell.Width, cell.Height, 7.0f, hb);
        }
        DrawText(g, names[i], cell.X, cell.Y, cell.Width, cell.Height, sel ? app.fonts.bodyBold : app.fonts.body,
                 dis ? kTextMuted : (sel ? kAccent : kTextSecondary), HAlign::Center, VAlign::Middle);
    }

    const wchar_t* desc = nullptr;
    switch (app.arch) {
    case Arch::X86:
        desc = T(L"成品是 32 位程序：32 / 64 位 Windows 都能打开，代价是单进程最多用 4 GB 内存。",
                 L"A 32-bit package: opens on both 32- and 64-bit Windows, but one process is capped at 4 GB of RAM.");
        break;
    case Arch::Dual:
        desc = T(L"成品仍是 32 位程序（32 位系统原生运行、64 位系统经 WOW64），包里带两个启动程序，按系统各取其一。",
                 L"Still a 32-bit package (native on 32-bit Windows, WOW64 on 64-bit) carrying two launchers; each system gets its own.");
        break;
    default:
        desc = T(L"成品是 64 位程序：只能在 64 位 Windows 上打开，体积最小、启动最快。",
                 L"A 64-bit package: 64-bit Windows only, and the smallest / quickest to start.");
        break;
    }
    DrawText(g, desc, l.archDesc.X, l.archDesc.Y, l.archDesc.Width, l.archDesc.Height, app.fonts.small,
             kTextSecondary, HAlign::Left, VAlign::Middle, true);

    Pen div(Color(255, 236, 240, 246), 1.0f);
    g.DrawLine(&div, 44.0f, l.panel.Y + 84.5f, 936.0f, l.panel.Y + 84.5f);

    // Row 2: the launcher used on 64-bit Windows. Only a dual package has two, so the row greys
    // out completely in the other two modes instead of pretending to be optional.
    const bool dualReady = app.arch == Arch::Dual;
    const bool run64Disabled = dis || !dualReady || !app.runChecked;
    DrawText(g, T(L"64 位程序", L"64-bit program"), 44, l.fieldRun64.Y + 6, 84, 24, app.fonts.body,
             run64Disabled ? kTextMuted : kTextSecondary, HAlign::Left, VAlign::Middle);
    DrawField(g, app, l.fieldRun64, app.edits[7].hwnd, run64Disabled);
    DrawPillButton(g, app, l.btnRun64, T(L"选择程序…", L"Choose…"), app.hoverBtn == ID_BTN_RUN64, run64Disabled);

    const wchar_t* note = nullptr;
    if (!app.runChecked) {
        note = T(L"「释放与启动」里尚未勾选自动运行程序，所以这里无需填写；包解开后不启动任何程序。",
                 L"Nothing is launched after extraction yet, so this row is not needed — the package will just unpack.");
    } else if (!dualReady) {
        note = T(L"第二个程序只在「双架构」下需要：切过去之后，这里填 64 位那一份，上面的「程序」填 32 位那一份。",
                 L"Only a dual package has two launchers: pick Dual, then put the 64-bit build here and the 32-bit one in Program.");
    } else {
        note = T(L"32 位 Windows 用「程序」那一份，64 位 Windows 用这一份；快捷方式与「释放后运行」都按系统选择。",
                 L"32-bit Windows uses the Program entry, 64-bit Windows uses this one — shortcuts and auto-launch follow the system.");
    }
    DrawText(g, note, l.archNote.X, l.archNote.Y, l.archNote.Width, l.archNote.Height, app.fonts.tiny,
             app.runChecked && dualReady ? kTextMuted : kTextSecondary, HAlign::Left, VAlign::Middle, true);

    // The rest of the fixed panel height carries the compatibility facts the switch is really
    // about: what the stub can open, and the two WOW64 traps the runtime works around.
    Pen primerDiv(Color(255, 236, 240, 246), 1.0f);
    const float py = l.panel.Y;
    g.DrawLine(&primerDiv, 44.0f, py + 164.5f, 936.0f, py + 164.5f);
    struct PrimerRow { const wchar_t* title; const wchar_t* desc; };
    const PrimerRow rows[2] = {
        { T(L"自解压头", L"Stub"),
          T(L"解包程序随之换位数：仅 64 位 / 仅 32 位各配一个头，双架构用 32 位头，所以三种成品都不会在对方的系统上打不开。",
            L"The extractor changes with it: one header per mode, and a dual package uses the 32-bit one, so no build refuses to open on the other system."),
        },
        { T(L"64 位系统上的细节", L"On 64-bit Windows"),
          T(L"双架构包在 WOW64 下把 %ProgramFiles% 等变量指向真正的 64 位目录，并临时关闭文件系统重定向，避免内容落进 Program Files (x86)。",
            L"A dual package maps %ProgramFiles% to the real 64-bit folder and lifts file-system redirection, so nothing lands in Program Files (x86)."),
        },
    };
    for (int i = 0; i < 2; ++i) {
        const float y = py + 168.0f + 24.0f * (float)i;
        DrawText(g, rows[i].title, 44.0f, y, 104.0f, 22.0f, app.fonts.small, kText, HAlign::Left, VAlign::Middle);
        DrawText(g, rows[i].desc, 156.0f, y, 936.0f - 156.0f, 22.0f, app.fonts.tiny, kTextMuted, HAlign::Left,
                 VAlign::Middle, true);
    }
}

void PaintBuilder(BuilderApp& app, HDC hdc, int W, int H) {
    app.bb.Ensure(hdc, W, H);
    if (!app.bb.hdc) return;
    Graphics g(app.bb.hdc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    g.ScaleTransform(app.scale, app.scale);

    Layout l = GetLayout(app);
    const float Wf = (float)kW, Hf = app.winH;

    // Background
    SolidBrush bg(kBg);
    g.FillRectangle(&bg, 0.0f, 0.0f, Wf, Hf);

    // Header: one solid ink band with a single ember rule along its lower edge. Nothing else is
    // drawn up here, so the title, the mark and the version pill are the only things competing for
    // attention - which is what a tool window needs from its header.
    {
        LinearGradientBrush hb(PointF(0, 0), PointF(0, l.headerH), kHeaderA, kHeaderB);
        g.FillRectangle(&hb, 0.0f, 0.0f, Wf, l.headerH);
        LinearGradientBrush rule(PointF(0, 0), PointF(Wf * 0.62f, 0), kAccent, WithAlpha(kAccent, 0));
        g.FillRectangle(&rule, 0.0f, l.headerH - 2.0f, Wf, 2.0f);
    }

    // The logo doubles as a link to the product page: a soft ring appears while hovering so the
    // hand cursor does not come as a surprise.
    {
        const RectF logo(26.0f, 23.0f, 46.0f, 46.0f);
        DrawBrandMark(g, logo);
        if (app.hoverBtn == ID_BTN_LOGO) {
            DrawSoftShadow(g, logo.X, logo.Y, logo.Width, logo.Height, 12.0f, 2, 90);
            Pen ring(Color(150, 255, 255, 255), 1.6f);
            DrawRoundRect(g, logo.X - 4.0f, logo.Y - 4.0f, logo.Width + 8.0f, logo.Height + 8.0f, 13.0f, ring);
        }
    }
    DrawText(g, L"FolderPack", 86, 13, 400, 36, app.fonts.brand, kWhite, HAlign::Left, VAlign::Middle);
    // The publisher's name sits in the header, as it would on any shipped tool: it is what tells a
    // colleague where the program came from. The account name stays Chinese on the English UI
    // because that is the string people search for.
    DrawText(g, T(L"星火智运维  ·  文件夹单文件打包器  ·  压缩、释放、启动，一步完成",
                  L"星火智运维  ·  Single-file package builder  ·  Compress, extract, launch"),
             86, 47, 700, 24, app.fonts.brandSub, kWhiteSoft, HAlign::Left, VAlign::Middle, true);

    // Version pill - and the About button, so the number people quote in a bug report is one click
    // away from the card that explains the rest of it.
    {
        const bool hov = app.hoverBtn == ID_BTN_ABOUT;
        SolidBrush pb(Color(hov ? 74 : 44, 255, 255, 255));
        FillRoundRect(g, l.pill.X, l.pill.Y, l.pill.Width, l.pill.Height, 14.0f, pb);
        Pen pp(Color(hov ? 132 : 78, 255, 255, 255), 1.0f);
        DrawRoundRect(g, l.pill.X + 0.5f, l.pill.Y + 0.5f, l.pill.Width - 1.0f, l.pill.Height - 1.0f, 14.0f, pp);
        SolidBrush dot(Color(255, 52, 211, 153));
        g.FillEllipse(&dot, l.pill.X + 16.0f, l.pill.Y + 10.5f, 7.0f, 7.0f);
        const std::wstring label = FormatStr(L"%s  ·  %s", FPK_VERSION_DISPLAY_W, BuildArch());
        DrawText(g, label, l.pill.X + 12.0f, l.pill.Y, l.pill.Width - 16.0f, l.pill.Height, app.fonts.pill, kWhite, HAlign::Center, VAlign::Middle);
    }

    // ---------------- Preset bar ----------------
    PaintSchemeBar(g, app, l);

    // ---------------- Card 1: Source & output ----------------
    DrawCard(g, l.card1);
    {
        const std::wstring cardTitle = T(L"源文件夹与输出", L"Source folder & output");
        DrawText(g, cardTitle, l.card1.X + 18, l.card1.Y + 11, 340, 24, app.fonts.cardTitle, kText, HAlign::Left, VAlign::Middle);
        // Required badge. Its x follows the measured title, so the wider English heading cannot run
        // into it the way a fixed offset would.
        RectF badge(l.card1.X + 26 + TextW(g, cardTitle, app.fonts.cardTitle), l.card1.Y + 15,
                    app.lang == UiLang::Zh ? 44.0f : 66.0f, 20.0f);
        SolidBrush bb(kAccentSoft);
        FillRoundRect(g, badge.X, badge.Y, badge.Width, badge.Height, 10.0f, bb);
        DrawText(g, T(L"必填", L"Required"), badge.X, badge.Y, badge.Width, badge.Height, app.fonts.badge, kAccent, HAlign::Center, VAlign::Middle);
        DrawText(g, T(L"支持把文件夹直接拖到窗口", L"Drag & drop a folder anywhere in this window"),
                 l.card1.X + l.card1.Width - 18 - 320, l.card1.Y + 11, 320, 24, app.fonts.small, kTextMuted, HAlign::Right, VAlign::Middle, true);

        RectF z = l.zone;
        bool hasSource = app.sourceValid && !app.sourceDir.empty();
        float mx = -1, my = -1;
        if (app.mouseTracked) {
            POINT pt; GetCursorPos(&pt); ScreenToClient(app.hwnd, &pt);
            mx = (float)pt.x / app.scale; my = (float)pt.y / app.scale;
        }
        bool zoneHover = mx >= z.X && mx <= z.X + z.Width && my >= z.Y && my <= z.Y + z.Height && app.state != State::Building;

        if (app.dragOver) {
            SolidBrush zb(Color(255, 253, 238, 228));
            FillRoundRect(g, z.X, z.Y, z.Width, z.Height, 12.0f, zb);
            Pen bp(kAccent, 1.8f);
            REAL dashOver[2] = { 5.0f, 3.5f };
            bp.SetDashPattern(dashOver, 2);
            DrawRoundRect(g, z.X + 0.8f, z.Y + 0.8f, z.Width - 1.6f, z.Height - 1.6f, 12.0f, bp);
            DrawFolderGlyph(g, RectF(z.X + 24, z.Y + 21, 40, 38), Color(255, 253, 234, 221), kAccent, Color(255, 168, 84, 30));
            DrawText(g, T(L"松开鼠标，导入这个文件夹", L"Drop the folder to import it"), z.X + 82, z.Y + 17, z.Width - 150, 26, app.fonts.bodyBold, kAccent, HAlign::Left, VAlign::Middle, true);
            DrawText(g, T(L"将自动统计文件并识别可运行的程序", L"Files will be scanned and a launcher suggested automatically"), z.X + 82, z.Y + 43, z.Width - 150, 20, app.fonts.small, kTextSecondary, HAlign::Left, VAlign::Middle, true);
        } else if (!hasSource) {
            SolidBrush zb(zoneHover ? Color(255, 253, 241, 231) : Color(255, 250, 248, 245));
            FillRoundRect(g, z.X, z.Y, z.Width, z.Height, 12.0f, zb);
            Pen bp(zoneHover ? Color(255, 214, 148, 96) : Color(255, 219, 214, 207), 1.5f);
            REAL dashes[2] = { 5.0f, 3.5f };
            bp.SetDashPattern(dashes, 2);
            DrawRoundRect(g, z.X + 0.8f, z.Y + 0.8f, z.Width - 1.6f, z.Height - 1.6f, 12.0f, bp);
            DrawFolderGlyph(g, RectF(z.X + 24, z.Y + 21, 40, 38), Color(255, 253, 234, 221), kAccent, Color(255, 168, 84, 30));
            DrawText(g, T(L"拖入文件夹，或点击这里浏览", L"Drop a folder here, or click to browse"), z.X + 82, z.Y + 16, z.Width - 150, 26, app.fonts.bodyBold, kText, HAlign::Left, VAlign::Middle, true);
            DrawText(g, T(L"自动包含所有子文件夹、空目录与隐藏文件", L"Includes all subfolders, empty folders and hidden files"), z.X + 82, z.Y + 42, z.Width - 150, 20, app.fonts.small, kTextMuted, HAlign::Left, VAlign::Middle, true);
            // plus button
            RectF plus(z.X + z.Width - 58, z.Y + 27, 28, 28);
            SolidBrush pb(zoneHover ? kAccent : kWhite);
            g.FillEllipse(&pb, plus);
            Pen pp(zoneHover ? kAccent : kAccentBorder, 1.2f);
            g.DrawEllipse(&pp, plus);
            DrawPlusGlyph(g, plus, zoneHover ? kWhite : kAccent, 2.0f);
        } else {
            SolidBrush zb(zoneHover ? Color(255, 252, 243, 235) : Color(255, 250, 248, 245));
            FillRoundRect(g, z.X, z.Y, z.Width, z.Height, 12.0f, zb);
            Pen bp(zoneHover ? Color(255, 226, 176, 138) : Color(255, 226, 231, 236), 1.2f);
            DrawRoundRect(g, z.X + 0.6f, z.Y + 0.6f, z.Width - 1.2f, z.Height - 1.2f, 12.0f, bp);
            RectF tile(z.X + 16, z.Y + 17, 48, 48);
            SolidBrush tb(Color(255, 253, 236, 226));
            FillRoundRect(g, tile.X, tile.Y, tile.Width, tile.Height, 12.0f, tb);
            DrawFolderGlyph(g, RectF(tile.X + 9, tile.Y + 10, 30, 28), Color(255, 252, 231, 217), kAccent, Color(255, 168, 84, 30));
            float textW = z.Width - 78 - 100;
            DrawText(g, BaseName(app.sourceDir), z.X + 78, z.Y + 10, textW, 25, app.fonts.bodyBold, kText, HAlign::Left, VAlign::Middle, true);
            DrawText(g, app.sourceDir, z.X + 78, z.Y + 34, textW, 19, app.fonts.small, kTextMuted, HAlign::Left, VAlign::Middle, false, true);
            std::wstring stat;
            if (app.stats.files == 0) {
                stat = T(L"空文件夹 · 没有可打包的文件", L"Empty folder · nothing to package");
            } else if (app.lang == UiLang::Zh) {
                stat = FormatStr(L"%d 个文件  ·  %d 个文件夹  ·  %s", app.stats.files, app.stats.dirs, FormatBytes(app.stats.bytes).c_str());
                if (app.stats.skipped > 0) stat += FormatStr(L"  ·  跳过 %d 个链接", app.stats.skipped);
                if (app.stats.junk > 0) stat += FormatStr(L"  ·  排除 %d 个系统文件", app.stats.junk);
            } else {
                stat = FormatStr(L"%d files  ·  %d folders  ·  %s", app.stats.files, app.stats.dirs, FormatBytes(app.stats.bytes).c_str());
                if (app.stats.skipped > 0) stat += FormatStr(L"  ·  %d links skipped", app.stats.skipped);
                if (app.stats.junk > 0) stat += FormatStr(L"  ·  %d system files excluded", app.stats.junk);
            }
            DrawText(g, stat, z.X + 78, z.Y + 53, textW, 20, app.fonts.small, app.stats.files == 0 ? kDanger : kTextSecondary, HAlign::Left, VAlign::Middle, true);
            DrawPillButton(g, app, RectF(z.X + z.Width - 86, z.Y + 26, 70, 30), T(L"更换", L"Change"), zoneHover,
                           app.state == State::Building);
        }

        // Row 2: the package file itself. It shares this card with the source because the two are
        // the two ends of the same job, and because the card it saves pays for the options below.
        const bool outDisabled = app.state == State::Building;
        DrawText(g, T(L"输出单文件", L"Output file"), 44, l.fieldOutput.Y + 6, 84, 24, app.fonts.body,
                 outDisabled ? kTextMuted : kTextSecondary, HAlign::Left, VAlign::Middle);
        DrawField(g, app, l.fieldOutput, app.edits[0].hwnd, outDisabled);
        DrawPillButton(g, app, l.btnOutput, T(L"另存为…", L"Save as…"), app.hoverBtn == 102, outDisabled);
    }

    // ---------------- Tab strip ----------------
    // The four cards below card 1 are folded into these tabs. A segmented strip rather than
    // rolling tabs: it uses the same control language as the compression switch, and every tab is
    // equally reachable no matter which one is open.
    {
        SolidBrush track(Color(255, 236, 240, 247));
        FillRoundRect(g, l.tabStrip.X, l.tabStrip.Y, l.tabStrip.Width, l.tabStrip.Height, 12.0f, track);
        Pen tb(Color(255, 226, 232, 242), 1.0f);
        DrawRoundRect(g, l.tabStrip.X + 0.5f, l.tabStrip.Y + 0.5f, l.tabStrip.Width - 1.0f,
                      l.tabStrip.Height - 1.0f, 12.0f, tb);
        const wchar_t* names[kTabCount] = {
            T(L"压缩", L"Compression"),
            T(L"释放与启动", L"Extraction & launch"),
            T(L"释放选项", L"Extraction options"),
            T(L"外观", L"Appearance"),
            T(L"架构", L"Architecture"),
        };
        for (int i = 0; i < kTabCount; ++i) {
            const RectF cell = l.tabs[i];
            const bool sel = app.activeTab == i;
            const bool hov = app.hoverBtn == ID_TAB_FIRST + i;
            if (sel) {
                DrawSoftShadow(g, cell.X, cell.Y, cell.Width, cell.Height, 9.0f, 3, 16);
                SolidBrush sb(kWhite);
                FillRoundRect(g, cell.X, cell.Y, cell.Width, cell.Height, 9.0f, sb);
                Pen bp(kAccentBorder, 1.0f);
                DrawRoundRect(g, cell.X + 0.5f, cell.Y + 0.5f, cell.Width - 1.0f, cell.Height - 1.0f, 9.0f, bp);
            } else if (hov) {
                SolidBrush hb(Color(120, 255, 255, 255));
                FillRoundRect(g, cell.X, cell.Y, cell.Width, cell.Height, 9.0f, hb);
            }
            DrawText(g, names[i], cell.X, cell.Y, cell.Width, cell.Height,
                     sel ? app.fonts.bodyBold : app.fonts.body,
                     sel ? kAccent : kTextSecondary, HAlign::Center, VAlign::Middle, true);
        }
    }

    // ---------------- Active panel ----------------
    // One card, repainted with the contents of the open tab; every tab renders into the same
    // fixed panel area (kPanelH) so the window height never changes.
    DrawCard(g, l.panel);
    switch (app.activeTab) {
    case 0: PaintCompressionPanel(g, app, l); break;
    case 1: PaintLaunchPanel(g, app, l); break;
    case 2: PaintOptionsPanel(g, app, l); break;
    case 3: PaintAppearancePanel(g, app, l); break;
    default: PaintArchPanel(g, app, l); break;
    }

    // ---------------- Footer ----------------
    {
        SolidBrush fb(kWhite);
        g.FillRectangle(&fb, 0.0f, l.footerY, Wf, Hf - l.footerY);
        Pen top(Color(255, 226, 232, 241), 1.0f);
        g.DrawLine(&top, 0.0f, l.footerY + 0.5f, Wf, l.footerY + 0.5f);

        if (app.state == State::Building) {
            float btnLeft = (float)kW - 26.0f;
            for (auto& b : app.buttons) btnLeft = std::min(btnLeft, b.rect.X);
            float barRight = app.buttons.empty() ? ((float)kW - 26.0f) : (btnLeft - 22.0f);
            float barW = barRight - 26.0f;
            int pct = app.permille / 10;
            std::wstring title;
            if (app.cancelRequested) {
                title = T(L"正在取消打包，请稍候…", L"Canceling the build, please wait…");
            } else {
                title = FormatStr(T(L"正在压缩并生成单文件…  %d%%", L"Compressing and building the package…  %d%%"), pct);
            }
            DrawText(g, title, 26, l.footerY + 4, barW - 8, 22, app.fonts.footerTitle, app.cancelRequested ? kTextSecondary : kText, HAlign::Left, VAlign::Middle, true);
            // progress bar
            SolidBrush track(Color(255, 228, 233, 242));
            FillRoundRect(g, 26, l.footerY + 28, barW, 8, 4.0f, track);
            float frac = (float)app.permille / 1000.0f;
            if (frac > 0.0005f) {
                float fw = barW * frac;
                if (fw < 8.0f) fw = 8.0f;
                SolidBrush pg(kAccent);
                FillRoundRect(g, 26, l.footerY + 28, fw, 8, 4.0f, pg);
            }
            std::wstring line2;
            if (app.cancelRequested) {
                line2 = T(L"正在完成当前步骤并清理临时文件…", L"Finishing the current step and cleaning up temporary files…");
            } else if (!app.currentFile.empty()) {
                line2 = FormatStr(T(L"%d / %d 个文件  ·  %s / %s  ·  %s", L"%d / %d files  ·  %s / %s  ·  %s"),
                                  app.filesDone + 1, app.filesTotal, FormatBytes(app.rawDone).c_str(), FormatBytes(app.rawTotal).c_str(), app.currentFile.c_str());
            } else {
                line2 = T(L"正在准备文件列表…", L"Preparing the file list…");
            }
            DrawText(g, line2, 26, l.footerY + 40, barW, 18, app.fonts.tiny, kTextMuted, HAlign::Left, VAlign::Middle, true);
        } else {
            // status dot + two lines
            float leftW = 520.0f;
            if (!app.buttons.empty()) leftW = app.buttons.front().rect.X - 26.0f - 22.0f;
            SolidBrush dot(app.statusColor);
            g.FillEllipse(&dot, 26.0f, l.footerY + 22.0f, 9.0f, 9.0f);
            if (app.state == State::Done) {
                const PackResult& r = app.lastResult;
                // The output name sits on the title line rather than in the detail line: the Done row
                // is four buttons wide, and name + size + ratio + time does not fit beside it.
                DrawText(g, FormatStr(T(L"打包完成  ·  %s", L"Build complete  ·  %s"), BaseName(app.lastBuiltOutput).c_str()),
                         44, l.footerY + 10, leftW - 18, 24, app.fonts.footerTitle, kSuccessDark, HAlign::Left, VAlign::Middle, true);
                std::wstring sub;
                double ratio = r.total_raw > 0 ? (double)r.total_comp * 100.0 / (double)r.total_raw : 0.0;
                if (app.lang == UiLang::Zh) {
                    sub = FormatStr(L"%s  ·  压缩后为原始的 %.0f%%  ·  用时 %s",
                                    FormatBytes(r.output_size).c_str(), ratio, FormatDuration(r.seconds).c_str());
                    if (r.skipped > 0) sub += FormatStr(L"  ·  跳过 %d 个链接", r.skipped);
                    if (r.junk > 0) sub += FormatStr(L"  ·  排除 %d 个系统文件", r.junk);
                } else {
                    sub = FormatStr(L"%s  ·  %.0f%% of original size  ·  %s",
                                    FormatBytes(r.output_size).c_str(), ratio, FormatDuration(r.seconds).c_str());
                    if (r.skipped > 0) sub += FormatStr(L"  ·  %d links skipped", r.skipped);
                    if (r.junk > 0) sub += FormatStr(L"  ·  %d system files excluded", r.junk);
                }
                DrawText(g, sub, 44, l.footerY + 32, leftW - 18, 20, app.fonts.small, kTextSecondary, HAlign::Left, VAlign::Middle, true);
            } else {
                DrawText(g, app.statusTitle, 44, l.footerY + 10, leftW - 18, 24, app.fonts.footerTitle,
                         app.statusColor.GetR() == kDanger.GetR() && app.statusColor.GetG() == kDanger.GetG() ? kDanger : kText, HAlign::Left, VAlign::Middle, true);
                DrawText(g, app.statusSub, 44, l.footerY + 32, leftW - 18, 20, app.fonts.small, kTextSecondary, HAlign::Left, VAlign::Middle, true);
            }
        }
    }

    for (auto& b : app.buttons) DrawButton(g, app, b);

    if (app.aboutOpen) DrawAboutCard(g, app);

    BitBlt(hdc, 0, 0, W, H, app.bb.hdc, 0, 0, SRCCOPY);
}

// ---------------------------------------------------------------------------
// Window helpers
// ---------------------------------------------------------------------------

float ComputeScale(HWND hwnd) {
    float s = GetWindowScale(hwnd);
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    float availW = (float)(wa.right - wa.left) - 24.0f;
    float availH = (float)(wa.bottom - wa.top) - 16.0f - 44.0f; // leave room for the title bar and borders
    if (availW > 100 && availH > 100) {
        float fit = std::min(availW / kW, availH / (float)kH);
        if (fit < s) s = fit;
    }
    if (s < 0.55f) s = 0.55f;
    return s;
}

void ApplyScaleAndResize(BuilderApp& app, int x, int y, bool move) {
    DWORD style = (DWORD)GetWindowLongPtrW(app.hwnd, GWL_STYLE);
    DWORD ex = (DWORD)GetWindowLongPtrW(app.hwnd, GWL_EXSTYLE);
    RECT rc{ 0, 0, (LONG)(kW * app.scale + 0.5f), (LONG)(app.winH * app.scale + 0.5f) };
    AdjustWindowRectEx(&rc, style, FALSE, ex);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (move) SetWindowPos(app.hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    else {
        RECT cur; GetWindowRect(app.hwnd, &cur);
        SetWindowPos(app.hwnd, nullptr, cur.left, cur.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    UpdateEditFonts(app);
    LayoutEdits(app);
}

void HandleEditChange(BuilderApp& app, int id) {
    if (app.suppressChange) return;
    ResetDoneIfNeeded(app);
    if (id == ID_EDIT_OUTPUT) {
        app.outputAuto = false;
    } else if (id == ID_EDIT_RUN) {
        app.runAuto = false;
    } else if (id == ID_EDIT_TARGET) {
        // Typing in the field means the text is the user's, not something derived from a preset.
        app.targetAuto = false;
    }
    ScheduleSave(app);
    InvalidateRect(app.hwnd, nullptr, FALSE);
}

void OnEnter(BuilderApp& app) {
    if (app.state == State::Idle) StartBuild(app);
    else if (app.state == State::Done) RunBuiltPackage(app);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    BuilderApp* app = (BuilderApp*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
        app = (BuilderApp*)cs->lpCreateParams;
        app->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)app);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    case WM_CREATE: {
        if (!app) return -1;
        g_app = app;
        ApplyWindowChrome(hwnd, true, true);
        app->fonts.Create(app->lang);
        app->whiteBrush = CreateSolidBrush(RGB(255, 255, 255));
        app->disabledBrush = CreateSolidBrush(RGB(248, 250, 252));
        app->editFont = MakeEditFont(app->lang, 13.0f, app->scale);

        // Embedded extractor stubs: 101 is the 64-bit build, 103 the 32-bit one (RT_RCDATA). Both
        // are checked at load time because a package built with the wrong one does not fail here -
        // it fails on the user's machine, with "not a valid Win32 application" and nothing to
        // explain it.
        auto loadStub = [](int id, std::vector<uint8_t>& into) {
            HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
            if (!res) return;
            DWORD sz = SizeofResource(nullptr, res);
            HGLOBAL hg = LoadResource(nullptr, res);
            const void* p = hg ? LockResource(hg) : nullptr;
            if (p && sz > 0) into.assign((const uint8_t*)p, (const uint8_t*)p + sz);
        };
        loadStub(101, app->stub);
        loadStub(103, app->stub32);
        if (app->stub.empty()) app->stubError = L"missing 64-bit stub resource";
        else if (app->stub32.empty()) app->stubError = L"missing 32-bit stub resource";

        AttachEdit(*app, app->edits[0], ID_EDIT_OUTPUT, T(L"选择输出单文件的位置与名称", L"Choose where to save the single-file EXE"));
        AttachEdit(*app, app->edits[1], ID_EDIT_TARGET, T(L"留空：释放到单文件所在目录下的同名文件夹", L"Empty: extract to a folder named after the EXE, next to it"));
        AttachEdit(*app, app->edits[2], ID_EDIT_RUN, T(L"例如 bin\\app.exe（相对于源文件夹）", L"e.g. bin\\app.exe (relative to the source folder)"));
        AttachEdit(*app, app->edits[3], ID_EDIT_ARGS, T(L"可选，例如 --silent --config \"my.ini\"", L"Optional, e.g. --silent --config \"my.ini\""));
        AttachEdit(*app, app->edits[4], ID_EDIT_ICON, T(L"留空：沿用运行程序的图标", L"Empty: icon of the program to run"));
        AttachEdit(*app, app->edits[5], ID_EDIT_VERSION, T(L"留空：沿用运行程序的版本信息", L"Empty: version info of the program to run"));
        AttachEdit(*app, app->edits[6], ID_EDIT_NAME_EN, T(L"选填：英文系统上显示的名称，留空则仍用文件名", L"Optional: name shown on English systems. Empty: use the file name"));
        AttachEdit(*app, app->edits[7], ID_EDIT_RUN64, T(L"双架构包：64 位 Windows 上运行的程序（相对于源文件夹）", L"Dual-arch only: program to run on 64-bit Windows (relative to the source folder)"));
        LayoutEdits(*app);
        EnableEdit(*app, ID_EDIT_RUN, false);
        EnableEdit(*app, ID_EDIT_ARGS, false);
        EnableEdit(*app, ID_EDIT_RUN64, false);

        DragAcceptFiles(hwnd, TRUE);
        app->dropTarget = new BuilderDropTarget(app);
        RegisterDragDrop(hwnd, app->dropTarget);

        SetReadyStatus(*app);
        BuildButtons(*app);
        // Bring back the last session. settings.ini is written automatically whenever something
        // changes, so a fresh launch normally opens exactly where the previous one was left.
        app->presets = LoadPresets();
        if (app->hasStartupState) {
            ApplySettings(*app, app->startupState);
            app->currentScheme = app->startupState.active_scheme;
            // A preset deleted from presets.ini (or by hand) must not be shown as selected.
            if (!app->currentScheme.empty() && FindScheme(*app, app->currentScheme) < 0) app->currentScheme.clear();
        }
        app->schemeSnapshot = SerializeSettings(CaptureSettings(*app));
        UpdateVisibleEdits(*app);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (app) {
            RECT rc; GetClientRect(hwnd, &rc);
            PaintBuilder(*app, hdc, rc.right - rc.left, rc.bottom - rc.top);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        if (!app) break;
        HDC dc = (HDC)wp;
        HWND ctl = (HWND)lp;
        bool isField = false;
        for (const EditCtx& e : app->edits) {
            if (e.hwnd && e.hwnd == ctl) { isField = true; break; }
        }
        if (isField) {
            if (IsWindowEnabled(ctl)) {
                SetTextColor(dc, RGB(16, 24, 40));
                SetBkColor(dc, RGB(255, 255, 255));
                return (LRESULT)app->whiteBrush;
            }
            // Disabled fields have to turn grey as a whole - text and background - or the field
            // looks editable and swallows the user's click for nothing.
            SetTextColor(dc, RGB(152, 162, 179));
            SetBkColor(dc, RGB(248, 250, 252));
            return (LRESULT)app->disabledBrush;
        }
        break;
    }
    case WM_COMMAND: {
        if (!app) break;
        int id = LOWORD(wp);
        int code = HIWORD(wp);
        if (IsFieldId(id)) {
            if (code == EN_CHANGE) {
                HandleEditChange(*app, id);
                return 0;
            }
            // The focus ring lives in the parent's painting (DrawField), so the parent has to be
            // repainted when focus moves between fields - including the icon / version fields.
            if (code == EN_SETFOCUS || code == EN_KILLFOCUS) {
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        break;
    }
    case WM_MOUSEMOVE: {
        if (!app) break;
        if (!app->mouseTracked) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            app->mouseTracked = true;
        }
        float x = (float)GET_X_LPARAM(lp) / app->scale;
        float y = (float)GET_Y_LPARAM(lp) / app->scale;
        int hover = HitTest(*app, x, y);
        if (hover != app->hoverBtn) {
            app->hoverBtn = hover;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        if (app) {
            app->mouseTracked = false;
            if (app->hoverBtn || app->pressedBtn) { app->hoverBtn = 0; app->pressedBtn = 0; InvalidateRect(hwnd, nullptr, FALSE); }
        }
        return 0;
    case WM_SETCURSOR:
        if (app && LOWORD(lp) == HTCLIENT) {
            POINT pt; GetCursorPos(&pt); ScreenToClient(hwnd, &pt);
            float x = (float)pt.x / app->scale, y = (float)pt.y / app->scale;
            bool hand = HitTest(*app, x, y) != 0;
            if (hand) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        }
        break;
    case WM_LBUTTONDOWN: {
        if (!app) break;
        float x = (float)GET_X_LPARAM(lp) / app->scale;
        float y = (float)GET_Y_LPARAM(lp) / app->scale;
        int pressed = HitTest(*app, x, y);
        if (pressed) {
            app->pressedBtn = pressed;
            SetCapture(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (!app) break;
        float x = (float)GET_X_LPARAM(lp) / app->scale;
        float y = (float)GET_Y_LPARAM(lp) / app->scale;
        int pressed = app->pressedBtn;
        app->pressedBtn = 0;
        if (GetCapture() == hwnd) ReleaseCapture();
        if (pressed) {
            int released = HitTest(*app, x, y);
            if (released == pressed) {
                switch (pressed) {
                case 101: BrowseSource(*app); break;
                case 102: BrowseOutput(*app); break;
                case 103: BrowseTarget(*app); break;
                case 104: BrowseRun(*app); break;
                case 106: ToggleRun(*app); break;
                case ID_BTN_TARGET_MENU: PostMessageW(hwnd, WM_APP_TARGET_MENU, 0, 0); break;
                case ID_BTN_ICON: BrowseIcon(*app); break;
                case ID_BTN_VERSION: BrowseVersion(*app); break;
                case ID_BTN_SCHEME_MENU: PostMessageW(hwnd, WM_APP_SCHEME_MENU, 0, 0); break;
                case ID_BTN_SCHEME_SAVE: SaveScheme(*app); break;
                case ID_BTN_SCHEME_DELETE: DeleteScheme(*app); break;
                case ID_BTN_LOGO:
                    // Opens the product page in the default browser; >32 means ShellExecute succeeded.
                    if ((INT_PTR)ShellExecuteW(hwnd, L"open", kLogoUrl, nullptr, nullptr, SW_SHOWNORMAL) <= 32) {
                        SetStatus(*app, T(L"无法打开网页", L"Cannot open the web page"),
                                  FormatStr(T(L"请手动访问：%s", L"Please visit: %s"), kLogoUrl), kDanger);
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    break;
                case ID_SEG_FAST:
                case ID_SEG_STANDARD:
                case ID_SEG_MAX: SetLevel(*app, pressed - ID_SEG_FAST); break;
                case ID_SEG_ARCH_X64:
                case ID_SEG_ARCH_X86:
                case ID_SEG_ARCH_DUAL: SetArch(*app, pressed - ID_SEG_ARCH_X64); break;
                case ID_BTN_RUN64: BrowseRun64(*app); break;
                default:
                    if (pressed >= ID_TAB_FIRST && pressed < ID_TAB_FIRST + kTabCount) {
                        SetActiveTab(*app, pressed - ID_TAB_FIRST);
                    } else if (pressed >= ID_OPT_FIRST && pressed < ID_OPT_FIRST + kOptCount) {
                        // The options panel owns a contiguous id range; everything else is a button.
                        ToggleOption(*app, pressed - ID_OPT_FIRST);
                    } else {
                        OnButton(*app, pressed);
                    }
                    break;
                }
            }
        } else if (app->aboutOpen) {
            // Clicking anywhere outside the card dismisses it, which is the way people expect to
            // leave a modal panel without hunting for the button.
            SetAboutOpen(*app, false);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_DROPFILES: {
        if (app) {
            HDROP hDrop = (HDROP)wp;
            UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
            std::wstring found;
            for (UINT i = 0; i < count; ++i) {
                UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
                if (len == 0) continue;
                std::wstring p(len + 1, L'\0');
                DragQueryFileW(hDrop, i, &p[0], len + 1);
                p.resize(len);
                if (IsDirectory(p)) { found = p; break; }
            }
            DragFinish(hDrop);
            if (!found.empty()) SelectSource(*app, found);
            else {
                SetStatus(*app, T(L"无法导入", L"Import failed"), T(L"请拖入一个文件夹（不是文件）。", L"Please drop a folder (not a file)."), kDanger);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;
    }
    case WM_APP_ENTER:
        if (app) OnEnter(*app);
        return 0;
    case WM_KEYDOWN:
        // Only reachable while the About card holds the focus: the fields forward their own Esc as
        // WM_APP_ESCAPE below, so this case is about one key in one state.
        if (app && app->aboutOpen && wp == VK_ESCAPE) {
            SetAboutOpen(*app, false);
            return 0;
        }
        break;
    case WM_APP_ESCAPE:
        if (app) {
            if (app->aboutOpen) { SetAboutOpen(*app, false); return 0; }
            if (app->state == State::Idle) PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }
        return 0;
    case WM_APP_TARGET_MENU:
        if (app) OpenTargetMenu(*app);
        return 0;
    case WM_APP_SCHEME_MENU:
        if (app) OpenSchemeMenu(*app);
        return 0;
    case WM_TIMER:
        if (app && wp == kTimerSave) {
            // Debounced write: typing keeps pushing the deadline out, and the file is only
            // touched once the user pauses.
            KillTimer(hwnd, kTimerSave);
            SaveLastState(CaptureSettings(*app));
        }
        return 0;
    case WM_APP_PROGRESS: {
        if (!app) break;
        ProgressMsg* m = (ProgressMsg*)lp;
        if (m) {
            app->permille = m->permille;
            app->filesDone = m->filesDone;
            app->filesTotal = m->filesTotal;
            app->rawDone = m->rawDone;
            app->rawTotal = m->rawTotal;
            app->currentFile = m->current;
            delete m;
            RECT fr{ 0, (LONG)(GetLayout(*app).footerY * app->scale), (LONG)(kW * app->scale + 0.5f), (LONG)(app->winH * app->scale + 0.5f) };
            InvalidateRect(hwnd, &fr, FALSE);
        }
        return 0;
    }
    case WM_APP_DONE: {
        if (!app) break;
        DoneMsg* m = (DoneMsg*)lp;
        if (m) {
            FinishBuild(*app, m->result);
            delete m;
        }
        if (app->closeWhenDone) {
            SaveStateNow(*app);
            DestroyWindow(hwnd);
        }
        return 0;
    }
    case WM_CLOSE: {
        if (!app) { DestroyWindow(hwnd); return 0; }
        if (app->state == State::Building && app->thread) {
            if (!ConfirmBox(*app, T(L"打包尚未完成", L"Building in progress"),
                            T(L"打包还在进行中。现在退出会放弃这次打包，已经写出的文件不会保留。",
                              L"The build is still running. Exiting now abandons it and removes the partial output."),
                            T(L"退出", L"Exit"), T(L"继续打包", L"Keep building"), true))
                return 0;
            // The dialog pumps messages, and a build that finishes while it is up delivers
            // WM_APP_DONE straight to it: by the time the box closes the worker is already gone and
            // the state is Done, so no second WM_APP_DONE will ever arrive to honour closeWhenDone.
            // Exit here instead of deferring.
            if (app->state != State::Building || !app->thread) {
                SaveStateNow(*app);
                DestroyWindow(hwnd);
                return 0;
            }
            app->closeWhenDone = true;
            app->cancel.store(true);
            app->cancelRequested = true;
            BuildButtons(*app);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        SaveStateNow(*app);
        DestroyWindow(hwnd);
        return 0;
    }
    case WM_DPICHANGED: {
        if (app) {
            app->scale = ComputeScale(hwnd);
            RECT* s = (RECT*)lp;
            ApplyScaleAndResize(*app, s->left, s->top, true);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_DESTROY: {
        if (app) {
            if (app->thread) {
                app->cancel.store(true);
                WaitForSingleObject(app->thread, INFINITE);
                CloseHandle(app->thread);
                app->thread = nullptr;
            }
            if (app->dropTarget) {
                RevokeDragDrop(hwnd);
                app->dropTarget->Release();
                app->dropTarget = nullptr;
            }
            DragAcceptFiles(hwnd, FALSE);
            app->fonts.Reset();
            app->bb.Destroy();
            if (app->editFont) { DeleteObject(app->editFont); app->editFont = nullptr; }
            if (app->whiteBrush) { DeleteObject(app->whiteBrush); app->whiteBrush = nullptr; }
            if (app->disabledBrush) { DeleteObject(app->disabledBrush); app->disabledBrush = nullptr; }
        }
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmdShow) {
    typedef BOOL(WINAPI* SetDpiCtxFn)(DPI_AWARENESS_CONTEXT);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        auto fn = (SetDpiCtxFn)(void*)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (fn) fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }
    OleInitialize(nullptr);
    GdiplusStartupInput gdipIn;
    ULONG_PTR gdipToken = 0;
    GdiplusStartup(&gdipToken, &gdipIn, nullptr);

    BuilderApp app;
    app.lang = ResolveLanguage(L"");
    // Read the last session before the window exists: the remembered tab decides which panel the
    // window opens on. The height itself is fixed. The settings are applied in WM_CREATE, once the
    // edit controls exist.
    if (LoadLastState(app.startupState)) app.hasStartupState = true;
    app.activeTab = app.hasStartupState ? app.startupState.active_tab : 1;
    if (app.activeTab < 0 || app.activeTab >= kTabCount) app.activeTab = 1;
    app.winH = (float)kH;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hIconSm = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"FolderPackBuilderWindowClass";
    RegisterClassExW(&wc);

    app.scale = ComputeScale(nullptr);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    DWORD exStyle = WS_EX_APPWINDOW;
    RECT rc{ 0, 0, (LONG)(kW * app.scale + 0.5f), (LONG)(app.winH * app.scale + 0.5f) };
    AdjustWindowRectEx(&rc, style, FALSE, exStyle);
    int winW = rc.right - rc.left, winH = rc.bottom - rc.top;
    std::wstring title = app.lang == UiLang::Zh ? L"FolderPack · 文件夹单文件打包器" : L"FolderPack · Single-file package builder";

    HWND hwnd = CreateWindowExW(exStyle, wc.lpszClassName, title.c_str(), style, CW_USEDEFAULT, CW_USEDEFAULT,
                                winW, winH, nullptr, nullptr, hInst, &app);
    if (!hwnd) return 1;
    app.hwnd = hwnd;
    CenterWindow(hwnd, winW, winH);
    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    GdiplusShutdown(gdipToken);
    OleUninitialize();
    return 0;
}
