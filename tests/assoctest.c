// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// assoctest.c - build\assoctest.exe: src\assoc.c, all of it, on a registry that's a file of its own and a Program Files
// that's a folder of its own, for tests\assoc_check.py. Nothing outside those two changes, and no window opens.
//
//   assoctest HIVE FOLDER register | unregister | install | uninstall
//   assoctest HIVE FOLDER set KEY VALUE      KEY: "HKLM\Software\..." or "HKCU\..."; its default value
//   assoctest HIVE FOLDER dump               every value: "HKLM\key|name|value"
#include "../src/rt.h"
#include <shellapi.h>
#include <shlobj.h>

// What would reach outside: Settings, Explorer, Windows' prompt (this is the administrator), the next restart
static HINSTANCE no_window(const wchar_t *what)
{
    rt_log("would open: %ls", what);
    return (HINSTANCE)(INT_PTR)33;
}

static BOOL no_prompt(SHELLEXECUTEINFOW *s)
{
    (void)s;
    rt_log("would ask for administrator rights");
    return FALSE;
}

static BOOL as_admin(void *out)
{
    ((TOKEN_ELEVATION *)out)->TokenIsElevated = 1;
    return TRUE;
}

static BOOL at_restart(const wchar_t *path)
{
    rt_log("at the next restart: %ls", path);
    return TRUE;
}

#undef ShellExecuteExW
#undef MoveFileExW
#define ShellExecuteW(window, verb, what, args, dir, show) no_window(what)
#define ShellExecuteExW no_prompt
#define SHChangeNotify(...) ((void)0)
#define GetTokenInformation(token, what, out, size, got) ((void)(got), as_admin(out))
#define MoveFileExW(from, to, how) at_restart(from)

#include "../src/assoc.c"

static void put(const char *fmt, ...)
{
    char line[4096];
    va_list ap;
    va_start(ap, fmt);
    DWORD n = (DWORD)rt_vsnprintf(line, sizeof(line), fmt, ap), done;
    va_end(ap);
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, n, &done, NULL);
}

static void dump(HKEY k, const wchar_t *path)
{
    static BYTE data[8192];
    wchar_t name[256];
    for (DWORD i = 0;; i++) {
        DWORD n = ARRAY_COUNT(name), size = sizeof(data) - 2, type;
        if (RegEnumValueW(k, i, name, &n, NULL, &type, data, &size))
            break;
        data[size] = data[size + 1] = 0;
        if (type == REG_DWORD)
            put("%ls|%ls|%u\n", path, name, *(unsigned *)data);
        else
            put("%ls|%ls|%ls\n", path, name, (wchar_t *)data);
    }
    for (DWORD i = 0;; i++) {
        DWORD n = ARRAY_COUNT(name);
        if (RegEnumKeyExW(k, i, name, &n, NULL, NULL, NULL, NULL))
            break;
        wchar_t *sub = rt_alloc(2048 * sizeof(wchar_t));
        HKEY inner;
        if (sub && !RegOpenKeyExW(k, name, 0, KEY_READ, &inner)) {
            wsprintfW(sub, L"%s\\%s", path, name);
            put("%ls||\n", sub);
            dump(inner, sub);
            RegCloseKey(inner);
        }
        rt_free(sub);
    }
}

static int run(int argc, wchar_t **argv)
{
    HKEY hive, machine, user;
    if (argc < 4 || RegLoadAppKeyW(argv[1], &hive, KEY_ALL_ACCESS, 0, 0)
        || RegCreateKeyExW(hive, L"HKLM", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &machine, NULL)
        || RegCreateKeyExW(hive, L"HKCU", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &user, NULL))
        return 100;
    if (RegOverridePredefKey(HKEY_LOCAL_MACHINE, machine) || RegOverridePredefKey(HKEY_CURRENT_USER, user)
        || !SetEnvironmentVariableW(L"ProgramFiles", argv[2]))
        return 101;
    const wchar_t *what = argv[3];
    if (!lstrcmpW(what, L"register"))
        return assoc_register();
    if (!lstrcmpW(what, L"unregister"))
        return assoc_unregister();
    if (!lstrcmpW(what, L"install"))
        return assoc_install();
    if (!lstrcmpW(what, L"uninstall"))
        return assoc_uninstall();
    if (!lstrcmpW(what, L"set") && argc > 5)
        return set_string(hive, argv[4], NULL, argv[5]) ? 0 : 1;
    if (!lstrcmpW(what, L"dump")) {
        dump(machine, L"HKLM");
        dump(user, L"HKCU");
        return 0;
    }
    return 102;
}

void at_entry(void)
{
    rt_init();
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    ExitProcess((UINT)run(argc, argv));
}
