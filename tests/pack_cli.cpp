#include "pack_core.h"
#include <cstdio>
#include <string>
#include <vector>

using namespace fpk;

// Applies one name from a --opts= list. Keeping the names short and hyphenated makes the test
// command lines readable: --opts=admin,delete,desktop,hide-dir.
static bool ApplyOpt(PackOptions& o, const std::wstring& name) {
    if (name == L"admin")          { o.request_admin = true;        return true; }
    if (name == L"silent")         { o.silent = true;               return true; }
    if (name == L"overwrite")      { o.overwrite = true;            return true; }
    if (name == L"keep")           { o.overwrite = false;           return true; }
    if (name == L"delete")         { o.delete_after_run = true;     return true; }
    if (name == L"desktop")        { o.desktop_shortcut = true;     return true; }
    if (name == L"start-menu")     { o.start_menu_shortcut = true;  return true; }
    if (name == L"hide-dir")       { o.hide_dir = true;             return true; }
    if (name == L"hide-files")     { o.hide_files = true;           return true; }
    return false;
}

static bool cb(const PackProgress& p, void*) {
    static int last = -1;
    int pct = p.permille / 10;
    if (pct != last) {
        last = pct;
        wprintf(L"\r%3d%%  %d/%d  %ls", pct, p.files_done, p.files_total, p.current_file.c_str());
    }
    return true;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 6) {
        wprintf(L"usage: pack_cli stub source output target run_path [run_args] [fast|std|max] [icon] [version] [--opts=a,b,...] [--name-en=text] [--arch=x64|x86|dual] [--run64=path]\n");
        wprintf(L"  icon: .ico file or a PE image; version: a PE image. \"-\" keeps the inherited value.\n");
        wprintf(L"  opts: admin silent overwrite keep delete desktop start-menu hide-dir hide-files\n");
        return 2;
    }
    FILE* f = _wfopen(argv[1], L"rb");
    if (!f) { wprintf(L"cannot open stub\n"); return 3; }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    std::vector<unsigned char> stub((size_t)sz);
    fread(stub.data(), 1, stub.size(), f); fclose(f);

    PackOptions o;
    o.source_dir = argv[2];
    o.output_file = argv[3];
    o.target_dir = argv[4];
    o.run_path = argv[5];
    o.run_args = argc > 6 ? argv[6] : L"";
    o.package_name = FileStem(argv[3]);
    if (argc > 7) {
        std::wstring lv = argv[7];
        if (lv == L"fast") o.compression = Compression::Fast;
        else if (lv == L"max") o.compression = Compression::Maximum;
        else o.compression = Compression::Standard;
    }
    // "-" stands for "not set", so a test can override only the version info and keep the icon.
    if (argc > 8 && std::wstring(argv[8]) != L"-") o.icon_file = argv[8];
    if (argc > 9 && std::wstring(argv[9]) != L"-") o.version_source = argv[9];

    // Scan every argument, so --opts and --name-en may be appended anywhere after the positional ones.
    const std::wstring kOpts = L"--opts=";
    const std::wstring kNameEn = L"--name-en=";
    const std::wstring kArch = L"--arch=";
    const std::wstring kRun64 = L"--run64=";
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a.compare(0, kNameEn.size(), kNameEn) == 0) { o.package_name_en = a.substr(kNameEn.size()); continue; }
        // The stub file itself is positional, but the arch flag is what goes into the header, so a
        // test can prove PackBuild refuses a 32-bit stub claimed to be a 64-bit package.
        if (a.compare(0, kArch.size(), kArch) == 0) {
            std::wstring v = a.substr(kArch.size());
            o.arch = v == L"x86" ? Arch::X86 : (v == L"dual" ? Arch::Dual : Arch::X64);
            continue;
        }
        if (a.compare(0, kRun64.size(), kRun64) == 0) { o.run_path_x64 = a.substr(kRun64.size()); continue; }
        if (a.compare(0, kOpts.size(), kOpts) != 0) continue;
        std::wstring list = a.substr(kOpts.size());
        size_t start = 0;
        while (start <= list.size()) {
            size_t comma = list.find(L',', start);
            std::wstring name = list.substr(start, comma == std::wstring::npos ? std::wstring::npos : comma - start);
            if (!name.empty() && !ApplyOpt(o, name)) {
                wprintf(L"unknown option: %ls\n", name.c_str());
                return 2;
            }
            if (comma == std::wstring::npos) break;
            start = comma + 1;
        }
    }

    PackResult r = PackBuild(o, stub.data(), stub.size(), cb, nullptr);
    wprintf(L"\n");
    if (r.ok()) {
        wprintf(L"OK output=%llu archive=%llu raw=%llu comp=%llu files=%d dirs=%d skipped=%d junk=%d time=%.2fs\n",
                (unsigned long long)r.output_size, (unsigned long long)r.archive_size, (unsigned long long)r.total_raw,
                (unsigned long long)r.total_comp, r.file_count, r.dir_count, r.skipped, r.junk, r.seconds);
        return 0;
    }
    wprintf(L"FAIL error=%d canceled=%d detail=%ls\n", (int)r.error, (int)r.canceled(), r.detail.c_str());
    return 1;
}
