// resget <exe> <type> <#id | name> <outfile>
// Dump a raw resource payload to disk for inspection.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

int wmain(int argc, wchar_t** argv) {
    if (argc < 5) {
        wprintf(L"usage: resget <exe> <type> <#id|name> <outfile>\n");
        return 2;
    }
    HMODULE mod = LoadLibraryExW(argv[1], NULL, LOAD_LIBRARY_AS_DATAFILE);
    if (!mod) {
        wprintf(L"load failed %lu\n", GetLastError());
        return 1;
    }
    LPCWSTR type = argv[2];
    if (_wcsicmp(argv[2], L"GROUP_ICON") == 0) type = MAKEINTRESOURCEW(14);
    else if (_wcsicmp(argv[2], L"ICON") == 0) type = MAKEINTRESOURCEW(3);
    else if (_wcsicmp(argv[2], L"VERSION") == 0) type = MAKEINTRESOURCEW(16);
    else if (_wcsicmp(argv[2], L"MANIFEST") == 0) type = MAKEINTRESOURCEW(24);

    HRSRC hr = NULL;
    if (argv[3][0] == L'#') {
        int id = _wtoi(argv[3] + 1);
        hr = FindResourceW(mod, MAKEINTRESOURCEW(id), type);
    } else {
        hr = FindResourceW(mod, argv[3], type);
    }
    if (!hr) {
        wprintf(L"not found %lu\n", GetLastError());
        return 1;
    }
    DWORD size = SizeofResource(mod, hr);
    HGLOBAL hg = LoadResource(mod, hr);
    void* p = LockResource(hg);
    FILE* f = _wfopen(argv[4], L"wb");
    if (!f) return 1;
    fwrite(p, 1, size, f);
    fclose(f);
    wprintf(L"type=%s id=%s size=%lu\n", argv[2], argv[3], size);
    return 0;
}
