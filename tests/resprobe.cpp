// resprobe <launcher.exe> — replicate pack_core's resource-inheritance reads and report each step.
#include <windows.h>
#include <stdio.h>
#include <string>
#include <vector>
#include <algorithm>

struct ResBlob { int id = 0; std::vector<unsigned char> data; };
struct ResNames { std::vector<int> ids; std::vector<std::wstring> names; };

static BOOL CALLBACK EnumResNameProc2(HMODULE, LPCWSTR, LPWSTR name, LONG_PTR lp) {
    ResNames* rn = (ResNames*)lp;
    if (IS_INTRESOURCE(name)) rn->ids.push_back((int)(INT_PTR)name);
    else rn->names.push_back(name);
    return TRUE;
}

static bool LoadResBlob(HMODULE mod, LPCWSTR type, LPCWSTR name, std::vector<unsigned char>& out) {
    HRSRC r = FindResourceW(mod, name, type);
    if (!r) return false;
    DWORD sz = SizeofResource(mod, r);
    if (sz == 0) return false;
    HGLOBAL g = LoadResource(mod, r);
    const void* p = g ? LockResource(g) : nullptr;
    if (!p) return false;
    const unsigned char* b = (const unsigned char*)p;
    out.assign(b, b + sz);
    return true;
}
static bool LoadResBlob(HMODULE mod, LPCWSTR type, int id, std::vector<unsigned char>& out) {
    return LoadResBlob(mod, type, MAKEINTRESOURCEW(id), out);
}

static std::vector<int> IconIdsOfGroup(const std::vector<unsigned char>& g) {
    std::vector<int> ids;
    if (g.size() < 6) return ids;
    unsigned short count = (unsigned short)(g[4] | (g[5] << 8));
    for (unsigned short i = 0; i < count; ++i) {
        size_t off = 6 + (size_t)i * 14 + 12;
        if (off + 2 > g.size()) break;
        ids.push_back((int)(unsigned short)(g[off] | (g[off + 1] << 8)));
    }
    return ids;
}


static BOOL CALLBACK LangProc(HMODULE, LPCWSTR, LPCWSTR, WORD wLang, LONG_PTR lp) {
    std::vector<WORD>* v = (std::vector<WORD>*)lp;
    v->push_back(wLang);
    return TRUE;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return 2;
    HMODULE mod = LoadLibraryExW(argv[1], NULL, LOAD_LIBRARY_AS_DATAFILE);
    if (!mod) { wprintf(L"load failed %lu\n", GetLastError()); return 1; }

    ResNames groups, icons, versions;
    EnumResourceNamesW(mod, RT_GROUP_ICON, EnumResNameProc2, (LONG_PTR)&groups);
    EnumResourceNamesW(mod, RT_ICON, EnumResNameProc2, (LONG_PTR)&icons);
    EnumResourceNamesW(mod, RT_VERSION, EnumResNameProc2, (LONG_PTR)&versions);

    wprintf(L"groups: ids=%zu names=%zu\n", groups.ids.size(), groups.names.size());
    for (int id : groups.ids) wprintf(L"  group id=%d\n", id);
    for (auto& n : groups.names) wprintf(L"  group name=%s\n", n.c_str());
    wprintf(L"icons: ids=%zu names=%zu\n", icons.ids.size(), icons.names.size());
    wprintf(L"versions: ids=%zu names=%zu\n", versions.ids.size(), versions.names.size());

    std::vector<unsigned char> gd;
    bool found = false;
    if (!groups.ids.empty()) {
        int gid = *std::min_element(groups.ids.begin(), groups.ids.end());
        found = LoadResBlob(mod, RT_GROUP_ICON, gid, gd);
        wprintf(L"load group by id %d -> %d size=%zu\n", gid, (int)found, gd.size());
    } else if (!groups.names.empty()) {
        found = LoadResBlob(mod, RT_GROUP_ICON, groups.names.front().c_str(), gd);
        wprintf(L"load group by name %s -> %d size=%zu\n", groups.names.front().c_str(), (int)found, gd.size());
    }
    if (found) {
        std::vector<int> used = IconIdsOfGroup(gd);
        wprintf(L"group references %zu images:", used.size());
        for (int id : used) wprintf(L" %d", id);
        wprintf(L"\n");
        int loaded = 0;
        for (int id : used) {
            std::vector<unsigned char> d;
            bool ok = LoadResBlob(mod, RT_ICON, id, d);
            wprintf(L"  icon %d -> %d size=%zu\n", id, (int)ok, d.size());
            if (ok) ++loaded;
        }
        wprintf(L"icons loaded=%d\n", loaded);
    }

    wprintf(L"--- languages of group #1 ---\n");
    std::vector<WORD> gl;
    EnumResourceLanguagesW(mod, RT_GROUP_ICON, MAKEINTRESOURCEW(1), LangProc, (LONG_PTR)&gl);
    for (WORD l : gl) wprintf(L"  group #1 lang=0x%04X\n", l);
    std::vector<WORD> il;
    EnumResourceLanguagesW(mod, RT_ICON, MAKEINTRESOURCEW(1), LangProc, (LONG_PTR)&il);
    for (WORD l : il) wprintf(L"  icon #1 lang=0x%04X\n", l);
    std::vector<WORD> vl;
    EnumResourceLanguagesW(mod, RT_VERSION, MAKEINTRESOURCEW(1), LangProc, (LONG_PTR)&vl);
    for (WORD l : vl) wprintf(L"  version #1 lang=0x%04X\n", l);
    FreeLibrary(mod);
    return 0;

}
