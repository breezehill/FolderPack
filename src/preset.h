#pragma once

#include "common.h"

#include <string>
#include <vector>

namespace fpk {

// Everything the builder window remembers between runs. One struct serves both the automatic
// "last used" file and the named presets: a preset is a saved copy of the same state, so a field
// added here cannot end up in one place but not the other.
struct BuilderSettings {
    std::wstring source_dir;
    std::wstring output_file;
    bool output_auto = true;        // output follows the source folder name until the user edits it
    std::wstring target_dir;
    bool target_auto = false;       // target was built from a drop-down preset
    std::wstring target_base;       // the preset container ("%LOCALAPPDATA%", "C:\", ...)
    bool run_checked = false;
    std::wstring run_path;
    std::wstring run_args;
    bool run_auto = true;
    // Dual-architecture packages only: the launcher used on 64-bit Windows, while run_path is the
    // one used on 32-bit Windows. Stored even when the current arch is not Dual, so switching the
    // segmented control back and forth does not lose the path the user picked.
    std::wstring run_path_x64;
    int arch = 0;                   // 0 x64 only, 1 x86 only, 2 dual (32-bit stub, two launchers)
    std::wstring icon_file;
    std::wstring version_source;
    std::wstring package_name_en;
    int level = 1;                  // 0 fast, 1 standard, 2 maximum

    // Extraction switches, same order as the checkboxes in the options panel.
    bool request_admin = true;
    bool silent = false;
    bool overwrite = true;
    bool delete_after_run = false;
    bool desktop_shortcut = false;
    bool start_menu_shortcut = false;
    bool hide_dir = false;
    bool hide_files = false;

    // UI position. Kept out of SerializeSettings so switching tabs never counts as "modified".
    int active_tab = 1;
    std::wstring active_scheme;
};

// Index of the last tab in the builder's tab strip. The clamp on the saved tab uses this instead of
// a literal: a stale `> 3` left over from a four-tab layout silently snapped the "Architecture"
// panel back to "Appearance" on every restart, and that kind of drift is invisible until someone
// counts the tabs by hand.
constexpr int kBuilderLastTab = 4;

struct Preset {
    std::wstring name;
    std::wstring saved_at;          // "YYYY-MM-DD HH:MM", shown in the list
    BuilderSettings settings;
};

// <Documents>\CeriSystemPlatform\FolderPack - a folder the user can find, copy to another
// machine or back up. Readers tolerate it not existing yet; writers create it.
std::wstring SettingsDir();
std::wstring LastStateFile();
std::wstring PresetsFile();

// Canonical text of the parameter block. It is both the on-disk form and the comparison used to
// tell whether the window still matches the preset it was loaded from.
std::wstring SerializeSettings(const BuilderSettings& s);

bool LoadLastState(BuilderSettings& out);
bool SaveLastState(const BuilderSettings& s);
std::vector<Preset> LoadPresets();
bool SavePresets(const std::vector<Preset>& presets);

} // namespace fpk
