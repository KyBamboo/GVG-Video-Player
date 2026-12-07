// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// assoc.c - GVG Player in Windows' "Open with" lists and Default apps:
//
//   gvg --register     for the current user, this gvg.exe (HKEY_CURRENT_USER,
//                      no administrator rights): for a build being worked on
//   gvg --unregister   takes that out again
//   gvg --install      for every user: copies this gvg.exe to
//                      %ProgramFiles%\GVG Player and registers that copy
//                      (HKEY_LOCAL_MACHINE), with an entry in Settings' list of
//                      installed apps; asks for administrator rights (UAC)
//   gvg --uninstall    removes the copy, the registration and the entry
//
// A registration is:
//   Software\Classes\GVGPlayer.Media                 a file type: its icon and
//                                                    "<gvg.exe>" "%1" to open
//   Software\Classes\GVGPlayer.Picture               the same for pictures
//   Software\GVG Player\Capabilities                 the app and the extensions it
//                                                    can open (FileAssociations)
//   Software\RegisteredApplications "GVG Player"     which lists it in Default apps
//   Software\Classes\<ext>\OpenWithProgids           GVGPlayer.Media or .Picture, for "Open with"
// It changes no default: Windows leaves that choice to each user, so
// --register and --install then open Settings at GVG Player's Default apps
// page. Once installed, --install removes the current user's own
// registration, which would otherwise win over the machine's and keep
// opening the build.
#include "rt.h"
#include <shellapi.h>
#include <shlobj.h>

#define PROGID L"GVGPlayer.Media"
#define PROGID_PICTURE L"GVGPlayer.Picture"
#define APP_NAME_W L"GVG Player"
#define APP_KEY L"Software\\GVG Player"
#define CAPS_KEY APP_KEY L"\\Capabilities"
#define UNINSTALL_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\GVG Player"

// What the Open dialog offers, but .ts (TypeScript's too) and .ifo (a DVD's
// title sets: GVG plays the folder)
static const wchar_t *const exts[] = {
    L".mp4", L".m4v", L".mkv", L".webm", L".mov", L".avi", L".wmv", L".asf", L".m2ts", L".mts", L".m2t", L".mpg",
    L".mpeg", L".vob", L".m1v", L".m2v", L".264", L".h264", L".hevc", L".265", L".3gp", L".flv", L".ogv", L".mp3",
    L".mp2", L".m4a", L".aac", L".flac", L".wav", L".w64", L".aif", L".aiff", L".aifc", L".au", L".snd", L".wma",
    L".ogg", L".opus", L".3g2", L".f4v", L".divx", L".tod", L".m2p", L".mk3d", L".mka", L".weba", L".oga", L".m4b",
    L".dv", L".dif", L".mxf", L".dnxhd", L".dnxhr",
};

// Pictures, all the Open dialog's (folder.c's): decoded by GVG where it has a decoder, the rest by Windows (cameras'
// raw files with its Raw Image Extension)
static const wchar_t *const picture_exts[] = {
    L".png", L".jpg", L".jpeg", L".jpe", L".jfif", L".gif", L".bmp", L".dib", L".tif", L".tiff", L".ico", L".webp",
    L".heic", L".heif", L".avif", L".jxr", L".wdp", L".jxl", L".cur", L".dds", L".pbm", L".pgm", L".ppm", L".pnm",
    L".pam", L".qoi", L".tga", L".hdr", L".pic", L".psd", L".psb", L".exr", L".svg", L".svgz", L".dng", L".cr2",
    L".cr3", L".crw", L".nef", L".nrw", L".arw", L".srf", L".sr2", L".orf", L".rw2", L".raf", L".pef", L".srw", L".x3f",
    L".3fr", L".iiq", L".rwl", L".erf", L".kdc", L".dcr", L".mrw", L".mos",
};

// dst = a + b + c, cut to fit
static void join(wchar_t *dst, size_t cap, const wchar_t *a, const wchar_t *b, const wchar_t *c)
{
    const wchar_t *parts[3] = { a, b, c };
    size_t n = 0;
    for (int i = 0; i < 3; i++)
        for (const wchar_t *s = parts[i]; s && *s && n + 1 < cap; s++)
            dst[n++] = *s;
    dst[n] = 0;
}

static bool set_value(HKEY root, const wchar_t *key, const wchar_t *name, DWORD type, const void *data, DWORD size)
{
    HKEY k;
    if (RegCreateKeyExW(root, key, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS)
        return false;
    LONG r = RegSetValueExW(k, name, 0, type, (const BYTE *)data, size);
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}

static bool set_string(HKEY root, const wchar_t *key, const wchar_t *name, const wchar_t *value)
{
    return set_value(root, key, name, REG_SZ, value, (DWORD)((rt_wcslen(value) + 1) * sizeof(wchar_t)));
}

static bool set_dword(HKEY root, const wchar_t *key, const wchar_t *name, DWORD value)
{
    return set_value(root, key, name, REG_DWORD, &value, sizeof(value));
}

// The registration (see the top) of exe under root
static bool write_registration(HKEY root, const wchar_t *exe)
{
    wchar_t quoted[MAX_PATH + 8], command[MAX_PATH + 16], icon[MAX_PATH + 8], key[128];
    join(quoted, ARRAY_COUNT(quoted), L"\"", exe, L"\"");
    join(command, ARRAY_COUNT(command), quoted, L" \"%1\"", NULL);
    join(icon, ARRAY_COUNT(icon), quoted, L",0", NULL);
    bool ok = set_string(root, L"Software\\Classes\\" PROGID, NULL, APP_NAME_W L" media")
           && set_string(root, L"Software\\Classes\\" PROGID L"\\DefaultIcon", NULL, icon)
           && set_string(root, L"Software\\Classes\\" PROGID L"\\shell\\open\\command", NULL, command)
           && set_string(root, L"Software\\Classes\\" PROGID_PICTURE, NULL, APP_NAME_W L" picture")
           && set_string(root, L"Software\\Classes\\" PROGID_PICTURE L"\\DefaultIcon", NULL, icon)
           && set_string(root, L"Software\\Classes\\" PROGID_PICTURE L"\\shell\\open\\command", NULL, command)
           && set_string(root, CAPS_KEY, L"ApplicationName", APP_NAME_W)
           && set_string(root, CAPS_KEY, L"ApplicationDescription", L"Plays video and audio files, and shows pictures.")
           && set_string(root, CAPS_KEY, L"ApplicationIcon", icon)
           && set_string(root, L"Software\\RegisteredApplications", APP_NAME_W, CAPS_KEY);
    for (size_t i = 0; ok && i < ARRAY_COUNT(exts) + ARRAY_COUNT(picture_exts); i++) {
        bool picture = i >= ARRAY_COUNT(exts);
        const wchar_t *ext = picture ? picture_exts[i - ARRAY_COUNT(exts)] : exts[i];
        const wchar_t *progid = picture ? PROGID_PICTURE : PROGID;
        join(key, ARRAY_COUNT(key), L"Software\\Classes\\", ext, L"\\OpenWithProgids");
        ok = set_string(root, CAPS_KEY L"\\FileAssociations", ext, progid) && set_string(root, key, progid, L"");
    }
    return ok;
}

static void delete_registration(HKEY root)
{
    wchar_t key[128];
    RegDeleteTreeW(root, L"Software\\Classes\\" PROGID);
    RegDeleteTreeW(root, L"Software\\Classes\\" PROGID_PICTURE);
    RegDeleteTreeW(root, APP_KEY);
    RegDeleteKeyValueW(root, L"Software\\RegisteredApplications", APP_NAME_W);
    for (size_t i = 0; i < ARRAY_COUNT(exts); i++) {
        join(key, ARRAY_COUNT(key), L"Software\\Classes\\", exts[i], L"\\OpenWithProgids");
        RegDeleteKeyValueW(root, key, PROGID);
    }
    for (size_t i = 0; i < ARRAY_COUNT(picture_exts); i++) {
        join(key, ARRAY_COUNT(key), L"Software\\Classes\\", picture_exts[i], L"\\OpenWithProgids");
        RegDeleteKeyValueW(root, key, PROGID_PICTURE);
    }
}

static void associations_changed(void)
{
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | SHCNF_FLUSH, NULL, NULL);
}

// Settings at GVG Player's own Default apps page (Windows 11), else Default apps
static void open_default_apps(bool machine)
{
    const wchar_t *page = machine ? L"ms-settings:defaultapps?registeredAppMachine=GVG%20Player"
                                  : L"ms-settings:defaultapps?registeredAppUser=GVG%20Player";
    if ((INT_PTR)ShellExecuteW(NULL, L"open", page, NULL, NULL, SW_SHOWNORMAL) <= 32)
        ShellExecuteW(NULL, L"open", L"ms-settings:defaultapps", NULL, NULL, SW_SHOWNORMAL);
}

static bool self_path(wchar_t *exe)
{
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    return n && n < MAX_PATH;
}

int assoc_register(void)
{
    wchar_t exe[MAX_PATH];
    if (!self_path(exe)) {
        rt_log("register: can't tell where gvg.exe is");
        return 1;
    }
    bool ok = write_registration(HKEY_CURRENT_USER, exe);
    associations_changed();
    if (!ok) {
        rt_log("register: writing the registry failed");
        return 1;
    }
    rt_log("register: GVG Player can open %d file types (%ls); to make it the default for them: Settings > "
           "Apps > Default apps > GVG Player", (int)(ARRAY_COUNT(exts) + ARRAY_COUNT(picture_exts)), exe);
    open_default_apps(false);
    return 0;
}

int assoc_unregister(void)
{
    delete_registration(HKEY_CURRENT_USER);
    associations_changed();
    rt_log("register: GVG Player removed from Open with and Default apps");
    return 0;
}

// ---------------------------------------------------------------------------
// --install / --uninstall: for every user, as administrator

enum { DONE, NOT_RUN, COPY_FAILED, REGISTRY_FAILED, NO_PATH };

static bool elevated(void)
{
    HANDLE token;
    TOKEN_ELEVATION e = { 0 };
    DWORD n;
    bool r = false;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        r = GetTokenInformation(token, TokenElevation, &e, sizeof(e), &n) && e.TokenIsElevated;
        CloseHandle(token);
    }
    return r;
}

// This gvg.exe again with args, as administrator (Windows asks first); its exit code
static DWORD run_elevated(const wchar_t *args)
{
    wchar_t exe[MAX_PATH];
    if (!self_path(exe))
        return NO_PATH;
    SHELLEXECUTEINFOW sei = { 0 };
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.lpVerb = L"runas";
    sei.lpFile = exe;
    sei.lpParameters = args;
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei) || !sei.hProcess) {
        rt_log("install: %s", GetLastError() == ERROR_CANCELLED ? "not allowed at Windows' prompt"
                                                                 : "couldn't run as administrator");
        return NOT_RUN;
    }
    WaitForSingleObject(sei.hProcess, INFINITE);
    DWORD code = NOT_RUN;
    GetExitCodeProcess(sei.hProcess, &code);
    CloseHandle(sei.hProcess);
    return code;
}

// %ProgramFiles%\GVG Player and the gvg.exe in it
static bool install_paths(wchar_t *dir, wchar_t *exe)
{
    wchar_t pf[MAX_PATH];
    DWORD n = ExpandEnvironmentStringsW(L"%ProgramFiles%", pf, MAX_PATH);
    if (!n || n > MAX_PATH || pf[0] == L'%')
        return false;
    join(dir, MAX_PATH, pf, L"\\GVG Player", NULL);
    join(exe, MAX_PATH, dir, L"\\gvg.exe", NULL);
    return true;
}

static DWORD install_as_admin(void)
{
    wchar_t self[MAX_PATH], dir[MAX_PATH], exe[MAX_PATH], quoted[MAX_PATH + 8], icon[MAX_PATH + 8],
            uninstall[MAX_PATH + 24];
    if (!self_path(self) || !install_paths(dir, exe))
        return NO_PATH;
    CreateDirectoryW(dir, NULL);
    if (lstrcmpiW(self, exe) && !CopyFileW(self, exe, FALSE))
        return COPY_FAILED; // (the installed copy is running, say)
    join(quoted, ARRAY_COUNT(quoted), L"\"", exe, L"\"");
    join(icon, ARRAY_COUNT(icon), quoted, L",0", NULL);
    join(uninstall, ARRAY_COUNT(uninstall), quoted, L" --uninstall", NULL);
    WIN32_FILE_ATTRIBUTE_DATA fa;
    DWORD kb = GetFileAttributesExW(exe, GetFileExInfoStandard, &fa) ? fa.nFileSizeLow / 1024 + 1 : 0;
    bool ok = write_registration(HKEY_LOCAL_MACHINE, exe)
           && set_string(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"DisplayName", APP_NAME_W)
           && set_string(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"DisplayIcon", icon)
           && set_string(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"UninstallString", uninstall)
           && set_string(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"InstallLocation", dir)
           && set_dword(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"EstimatedSize", kb)
           && set_dword(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"NoModify", 1)
           && set_dword(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"NoRepair", 1);
    associations_changed();
    return ok ? DONE : REGISTRY_FAILED;
}

static DWORD uninstall_as_admin(void)
{
    wchar_t self[MAX_PATH], dir[MAX_PATH], exe[MAX_PATH];
    if (!self_path(self) || !install_paths(dir, exe))
        return NO_PATH;
    delete_registration(HKEY_LOCAL_MACHINE);
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, UNINSTALL_KEY);
    associations_changed();
    if (!lstrcmpiW(self, exe)) { // the installed copy, running: gone at the next restart
        MoveFileExW(exe, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
        MoveFileExW(dir, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
    } else {
        DeleteFileW(exe);
        RemoveDirectoryW(dir);
    }
    return DONE;
}

// The administrator's part, run by --install and --uninstall through Windows' prompt
int assoc_install_elevated(void)
{
    return elevated() ? (int)install_as_admin() : NOT_RUN;
}

int assoc_uninstall_elevated(void)
{
    return elevated() ? (int)uninstall_as_admin() : NOT_RUN;
}

int assoc_install(void)
{
    wchar_t dir[MAX_PATH], exe[MAX_PATH];
    if (!install_paths(dir, exe)) {
        rt_log("install: can't find the Program Files folder");
        return NO_PATH;
    }
    DWORD r = elevated() ? install_as_admin() : run_elevated(L"--install-elevated");
    if (r == DONE) {
        delete_registration(HKEY_CURRENT_USER); // this user's own would win over the machine's
        rt_log("install: GVG Player is in %ls for every user; each can make it the default in Settings > Apps > "
               "Default apps > GVG Player", dir);
        open_default_apps(true);
    } else if (r == COPY_FAILED) {
        rt_log("install: copying gvg.exe to %ls failed (is that copy playing something?)", dir);
    } else if (r == REGISTRY_FAILED) {
        rt_log("install: copied, but writing the registry failed");
    }
    associations_changed();
    return (int)r;
}

int assoc_uninstall(void)
{
    DWORD r = elevated() ? uninstall_as_admin() : run_elevated(L"--uninstall-elevated");
    if (r == DONE)
        rt_log("uninstall: GVG Player removed from Program Files, Open with and Default apps");
    return (int)r;
}
