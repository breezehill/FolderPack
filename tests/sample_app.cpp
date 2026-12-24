// Sample program used as the SFX launch target in the regression run.
// It records its working directory and arguments into launched.txt so the test can prove that the
// stub started it *from the extraction folder*, and it carries a real icon + version resource so the
// package's inherited properties can be compared against it.
#include <windows.h>
#include <cstdio>

int wmain(int argc, wchar_t** argv) {
    wchar_t cwd[MAX_PATH] = L"";
    GetCurrentDirectoryW(MAX_PATH, cwd);
    FILE* f = nullptr;
    _wfopen_s(&f, L"launched.txt", L"w, ccs=UTF-8");
    if (f) {
        fwprintf(f, L"cwd=%ls\n", cwd);
        fwprintf(f, L"argc=%d\n", argc);
        for (int i = 0; i < argc; ++i) fwprintf(f, L"arg[%d]=%ls\n", i, argv[i]);
        fclose(f);
    }
    return 0;
}
