// Version number of FolderPack, in one place.
//
// Three consumers read it and none of them can read the others' format:
//   - builder.cpp    shows it in the header pill and in the About card,
//   - builder.rc     puts it in VERSIONINFO, which is what Explorer's Properties shows,
//   - app.manifest   carries an assembly version that Windows compares when side-by-side
//                    installing (see the note in that file).
//
// The resource compiler has no C++ preprocessor quirks beyond the plain one, so everything here is
// deliberately a bare #define with no types, no includes and no concatenation at use site. The
// narrow (A) forms exist for the .rc only; the wide (W) forms for the C++ side.
//
// Release checklist: bump these four numbers, then bump app.manifest to match. Nothing else in the
// tree spells a version out, so a missed site cannot happen - but a stale manifest can, and that is
// the one Windows caches.
#pragma once

#define FPK_VERSION_MAJOR 1
#define FPK_VERSION_MINOR 1
#define FPK_VERSION_PATCH 0
#define FPK_VERSION_BUILD 0

// Three-part form: what a person reads ("1.1.0").
#define FPK_VERSION_A  "1.1.0"
#define FPK_VERSION_W  L"1.1.0"

// Four-part form: what VERSIONINFO and file properties show ("1.1.0.0").
#define FPK_VERSION_A4 "1.1.0.0"
#define FPK_VERSION_W4 L"1.1.0.0"

// Short form for the header pill, where the patch digit would only add noise next to the
// architecture tag. Kept as its own define because "v1.1" is not derivable from the A/W strings
// without string surgery, and string surgery in a #define is how versions drift.
#define FPK_VERSION_DISPLAY_W L"v1.1"
