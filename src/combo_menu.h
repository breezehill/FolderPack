#pragma once

#include "common.h"
#include "ui_util.h"

#include <string>
#include <vector>

namespace ui {

// One line of a drop-down panel. `Header` rows are group titles: they cannot be chosen and are
// skipped by the keyboard. `Choice` rows carry the literal value the caller wants written.
struct ComboRow {
    enum Kind { Header, Choice };
    Kind kind = Choice;
    std::wstring label;  // first line, e.g. "%LOCALAPPDATA%" or "C:  Windows"
    std::wstring hint;   // second line, muted, e.g. the resolved path
    std::wstring meta;   // right aligned on the first line, e.g. free space
    std::wstring value;  // caller payload, opaque to this module
    bool warn = false;   // paint `meta` in amber (destinations that need elevation)
};

// Opens the panel right below `anchor` (owner client coordinates, logical pixels) and runs a
// modal message loop, exactly like TrackPopupMenu does. Returns the chosen row index or -1.
int ShowComboMenu(HWND owner, const RectF& anchor, const std::vector<ComboRow>& rows, float scale,
                  Font* labelFont, Font* hintFont, Font* headerFont, int selected);

} // namespace ui
