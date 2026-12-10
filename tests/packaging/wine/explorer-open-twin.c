/* The shell call of packaging/windows/explorer-open-check.ps1, in C, for
 * Wine, where Windows PowerShell and its C# compiler don't run: the same
 * calls, in the same order, with the same flags. Built with llvm-mingw:
 *
 *   x86_64-w64-mingw32-clang -O1 -municode -o explorer-open-twin.exe explorer-open-twin.c -lshell32 -lshlwapi -lole32 -luuid -luser32 -ladvapi32
 *
 * Usage: explorer-open-twin.exe assoc <.ext>
 *        explorer-open-twin.exe open <"" or a ProgID> <file>...
 * Prints what each call returned; exit code 0 when InvokeCommand returned S_OK. */
#define COBJMACROS
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void assoc(const wchar_t *ext)
{
    wchar_t out[1024];
    DWORD size = 1024;
    HRESULT hr = AssocQueryStringW(ASSOCF_NOTRUNCATE | ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_EXECUTABLE, ext, L"open", out, &size);
    wprintf(L"AssocQueryString(EXECUTABLE, %ls) = 0x%08lx %ls\n", ext, (unsigned long)hr, hr == S_OK ? out : L"");
    size = 1024;
    hr = AssocQueryStringW(ASSOCF_NOTRUNCATE | ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_FRIENDLYAPPNAME, ext, L"open", out, &size);
    wprintf(L"AssocQueryString(FRIENDLYAPPNAME, %ls) = 0x%08lx %ls\n", ext, (unsigned long)hr, hr == S_OK ? out : L"");
}

int wmain(int argc, wchar_t **argv)
{
    if (argc >= 3 && !wcscmp(argv[1], L"assoc")) { assoc(argv[2]); return 0; }
    if (argc < 4 || wcscmp(argv[1], L"open")) { fwprintf(stderr, L"usage: assoc <.ext> | open <progid or \"\"> <file>...\n"); return 2; }
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    const wchar_t *progId = argv[2];
    int n = argc - 3;
    PIDLIST_ABSOLUTE *full = calloc(n, sizeof *full);
    PCUITEMID_CHILD *child = calloc(n, sizeof *child);
    IShellFolder *psf = NULL;
    for (int i = 0; i < n; i++) {
        SFGAOF attrs;
        HRESULT hr = SHParseDisplayName(argv[3 + i], NULL, &full[i], 0, &attrs);
        if (hr != S_OK) { wprintf(L"SHParseDisplayName(%ls) = 0x%08lx\n", argv[3 + i], (unsigned long)hr); return 1; }
        IShellFolder *p = NULL;
        hr = SHBindToParent(full[i], &IID_IShellFolder, (void **)&p, &child[i]);
        if (hr != S_OK) { wprintf(L"SHBindToParent = 0x%08lx\n", (unsigned long)hr); return 1; }
        if (i == 0) psf = p; else IShellFolder_Release(p);
    }
    IContextMenu *cm = NULL;
    HRESULT hr;
    if (!*progId) {
        hr = IShellFolder_GetUIObjectOf(psf, NULL, n, child, &IID_IContextMenu, NULL, (void **)&cm);
        wprintf(L"GetUIObjectOf(%d items) = 0x%08lx\n", n, (unsigned long)hr);
    } else {
        HKEY key = NULL;
        LONG rc = RegOpenKeyExW(HKEY_CLASSES_ROOT, progId, 0, KEY_READ, &key);
        if (rc) { wprintf(L"RegOpenKeyEx(%ls) = %ld\n", progId, rc); return 1; }
        DEFCONTEXTMENU dcm = {0};
        dcm.psf = psf;
        dcm.cidl = n;
        dcm.apidl = child;
        dcm.cKeys = 1;
        dcm.aKeys = &key;
        hr = SHCreateDefaultContextMenu(&dcm, &IID_IContextMenu, (void **)&cm);
        wprintf(L"SHCreateDefaultContextMenu(%d items, %ls) = 0x%08lx\n", n, progId, (unsigned long)hr);
    }
    if (hr != S_OK || !cm) return 1;
    /* As the step does: the menu for the default item only
     * (CMF_DEFAULTONLY), then the verb "open". EXPLORER_TWIN_HOW=default-item
     * (a try for Wine, which gives no item that way): the whole menu, and
     * its default item by its command id, as Explorer invokes a double-click. */
    const char *how = getenv("EXPLORER_TWIN_HOW");
    int byItem = how && !strcmp(how, "default-item");
    UINT flags = CMF_DEFAULTONLY;
    HMENU menu = CreatePopupMenu();
    hr = IContextMenu_QueryContextMenu(cm, menu, 0, 1, 0x7FFF, flags);
    UINT def = GetMenuDefaultItem(menu, FALSE, 0);
    wprintf(L"QueryContextMenu(CMF_DEFAULTONLY) = 0x%08lx (%d items, default id %d)\n",
            (unsigned long)hr, GetMenuItemCount(menu), (int)def);
    if (!byItem)
        def = (UINT)-1;
    else if (SUCCEEDED(hr) && def == (UINT)-1) {
        DestroyMenu(menu);
        menu = CreatePopupMenu();
        hr = IContextMenu_QueryContextMenu(cm, menu, 0, 1, 0x7FFF, CMF_NORMAL);
        def = GetMenuDefaultItem(menu, FALSE, 0);
        wprintf(L"QueryContextMenu(CMF_NORMAL) = 0x%08lx (%d items, default id %d)\n", (unsigned long)hr, GetMenuItemCount(menu), (int)def);
    }
    if (FAILED(hr)) return 1;
    CMINVOKECOMMANDINFOEX ici = {0};
    ici.cbSize = sizeof ici;
    ici.fMask = CMIC_MASK_UNICODE | CMIC_MASK_NOASYNC | CMIC_MASK_FLAG_NO_UI;
    if (def != (UINT)-1) {
        ici.lpVerb = MAKEINTRESOURCEA(def - 1);
        ici.lpVerbW = MAKEINTRESOURCEW(def - 1);
    } else {
        ici.lpVerb = "open";
        ici.lpVerbW = L"open";
    }
    ici.nShow = SW_SHOWNORMAL;
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    hr = IContextMenu_InvokeCommand(cm, (CMINVOKECOMMANDINFO *)&ici);
    QueryPerformanceCounter(&t1);
    wprintf(L"InvokeCommand(%ls) = 0x%08lx in %.0f ms\n", def != (UINT)-1 ? L"default item" : L"open", (unsigned long)hr, (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart);
    for (int i = 0; i < GetMenuItemCount(menu); i++) {
        wchar_t text[128] = L"";
        GetMenuStringW(menu, i, text, 128, MF_BYPOSITION);
        wprintf(L"  menu item %d: id %d %ls\n", i, (int)GetMenuItemID(menu, i), text);
    }
    fflush(stdout);
    /* The shell may hand the files on from a thread of its own: this
     * process stays a moment, as PowerShell does in the step. */
    Sleep(5000);
    return hr == S_OK ? 0 : 1;
}
