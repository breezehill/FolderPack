// resdump <exe> - list RT_GROUP_ICON / RT_ICON / RT_VERSION / RT_MANIFEST resources (numeric + named ids).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>

static BOOL cb(HMODULE mod, LPCWSTR type, LPWSTR name, LONG_PTR lp) {
    const wchar_t* tn = L"?";
    if (IS_INTRESOURCE(type)) {
        static wchar_t buf[8][32];
        static int slot = 0;
        wchar_t* b = buf[slot = (slot + 1) % 8];
        if (type == RT_ICON) tn = L"ICON";
        else if (type == RT_GROUP_ICON) tn = L"GROUP_ICON";
        else if (type == RT_VERSION) tn = L"VERSION";
        else if (type == RT_MANIFEST) tn = L"MANIFEST";
        else if (type == RT_STRING) tn = L"STRING";
        else { swprintf(b, 32, L"#%d", (int)(INT_PTR)type); tn = b; }
    } else {
        tn = type;
    }
    if (IS_INTRESOURCE(name)) wprintf(L"%ls id=%d\n", tn, (int)(INT_PTR)name);
    else wprintf(L"%ls name=%ls\n", tn, name);
    (void)lp; (void)mod;
    return TRUE;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return 1;
    HMODULE m = LoadLibraryExW(argv[1], NULL, LOAD_LIBRARY_AS_DATAFILE);
    if (!m) { wprintf(L"cannot load %ls (%lu)\n", argv[1], GetLastError()); return 2; }
    EnumResourceNamesW(m, RT_GROUP_ICON, cb, 0);
    EnumResourceNamesW(m, RT_ICON, cb, 0);
    EnumResourceNamesW(m, RT_VERSION, cb, 0);
    EnumResourceNamesW(m, RT_MANIFEST, cb, 0);
    FreeLibrary(m);
    return 0;
}
