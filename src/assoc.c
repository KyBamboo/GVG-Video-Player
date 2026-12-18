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
//   Software\Classes\GVGPlayer.Model                 and for 3D models and drawings
//   Software\GVG Player\Capabilities                 the app and the extensions it
//                                                    can open (FileAssociations)
//   Software\RegisteredApplications "GVG Player"     which lists it in Default apps
//   Software\Classes\<ext>\OpenWithProgids           GVGPlayer.Media, .Picture or .Model, for "Open with"
//   Software\Classes\CLSID\{3D7C506A-...}           File Explorer's thumbnails of 3D models and of pictures Windows
//   Software\Classes\<ext>\ShellEx\{E357FCCD-...}   has none for (thumbs.c): the DLL, which gvg.exe has inside it
//                                                    and writes out beside itself (an extension another program has
//                                                    thumbnails for is left to it, but for Windows' own 3MF one: it
//                                                    shows only pictures that are in the file. --uninstall puts that
//                                                    back)
// It changes no default: Windows leaves that choice to each user, so
// --register and --install then open Settings at GVG Player's Default apps
// page. Once installed, --install removes the current user's own
// registration, which would otherwise win over the machine's and keep
// opening the build.
#include "rt.h"
#include "thumbs.h"
#include "image.h"
#include <shellapi.h>
#include <shlobj.h>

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

// 3D models and drawings (folder.c's too)
static const wchar_t *const model_exts[] = { L".stl", L".obj", L".3mf", L".fbx", L".dxf", L".step", L".stp" };

static const struct FileKind {
    const wchar_t *progid, *name;
    const wchar_t *const *exts;
    size_t n;
} kinds[] = {
    { L"GVGPlayer.Media", APP_NAME_W L" media", exts, ARRAY_COUNT(exts) },
    { L"GVGPlayer.Picture", APP_NAME_W L" picture", picture_exts, ARRAY_COUNT(picture_exts) },
    { L"GVGPlayer.Model", APP_NAME_W L" model", model_exts, ARRAY_COUNT(model_exts) },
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

// The value's text, "" if there's none (or it doesn't fit)
static void get_string(HKEY root, const wchar_t *key, const wchar_t *name, wchar_t *out, size_t cap)
{
    DWORD size = (DWORD)(cap * sizeof(wchar_t));
    if (RegGetValueW(root, key, name, RRF_RT_REG_SZ, NULL, out, &size) != ERROR_SUCCESS)
        out[0] = 0;
}

// ---------------------------------------------------------------------------
// Thumbnails of 3D models and pictures

// The DLL's path beside exe
static bool thumbs_path(const wchar_t *exe, wchar_t *dll)
{
    size_t dir = (size_t)(rt_path_filename(exe) - exe);
    if (dir + rt_wcslen(THUMBS_DLL) + 8 > MAX_PATH) // (8: for what take_away adds)
        return false;
    memcpy(dll, exe, dir * sizeof(wchar_t));
    lstrcpyW(dll + dir, THUMBS_DLL);
    return true;
}

// The file gone, or (Windows has it loaded) at least out of the way under another name, to go at the next restart
static bool take_away(const wchar_t *path)
{
    wchar_t old[MAX_PATH + 8];
    bool gone = DeleteFileW(path) || GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
    for (wchar_t n = L'0'; n <= L'9'; n++) { // (and those that were before, if they're free now)
        wchar_t end[6] = { L'.', L'o', L'l', L'd', n, 0 };
        join(old, ARRAY_COUNT(old), path, end, NULL);
        if (!DeleteFileW(old) && GetLastError() == ERROR_FILE_NOT_FOUND && !gone && MoveFileW(path, old)) {
            MoveFileExW(old, NULL, MOVEFILE_DELAY_UNTIL_REBOOT); // (only an administrator may)
            gone = true;
        }
    }
    return gone;
}

// The DLL this gvg.exe has inside it, written to path unless it's there already
static bool put_thumbs_dll(const wchar_t *path)
{
    HRSRC r = FindResourceW(NULL, THUMBS_RESOURCE, (const wchar_t *)RT_RCDATA);
    HGLOBAL g = r ? LoadResource(NULL, r) : NULL;
    const void *data = g ? LockResource(g) : NULL;
    DWORD size = r ? SizeofResource(NULL, r) : 0, put = 0;
    if (!data || !size)
        return false;
    size_t n;
    uint8_t *there = image_read_file(path, (size_t)64 << 20, &n);
    bool same = there && n == size && !memcmp(there, data, size);
    rt_free(there);
    if (same)
        return true;
    if (!take_away(path))
        return false;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    bool ok = WriteFile(f, data, size, &put, NULL) && put == size;
    CloseHandle(f);
    if (!ok)
        DeleteFileW(path);
    return ok;
}

#define WINDOWS_3MF L"{E64164EB-1AE0-4C50-BAEF-A413C2B3A4BC}" // "Microsoft 3MF Shell Thumbnail and Preview Handler"
#define WINDOWS_PICTURES L"{C7657C4A-9F68-40FA-A4DF-96BC08EB3551}" // its handler of the pictures it decodes itself

static void thumbs_class(const ThumbKind *t, wchar_t *id, size_t cap)
{
    wchar_t end[3] = { t->digit, L'}', 0 };
    join(id, cap, THUMBS_CLASS_ROOT, end, NULL);
}

// Whether another program makes thumbnails of this kind of file: one GVG's would replace, or (what's under
// SystemFileAssociations, where Windows looks last) come before. Windows' own don't count.
static bool thumbs_taken(HKEY root, const ThumbKind *t, const wchar_t *id)
{
    static const wchar_t *const where[2] = { L"Software\\Classes\\", L"Software\\Classes\\SystemFileAssociations\\" };
    for (int k = 0; k < 2; k++)
        for (int machine = 0; machine < 2; machine++) { // (for this user alone: what there is for everyone, too)
            wchar_t key[160], has[64];
            if (!machine && root == HKEY_LOCAL_MACHINE)
                continue;
            join(key, ARRAY_COUNT(key), where[k], t->ext, L"\\ShellEx\\" THUMBS_HANDLER);
            get_string(machine ? HKEY_LOCAL_MACHINE : root, key, NULL, has, ARRAY_COUNT(has));
            if (has[0] && lstrcmpiW(has, id) && lstrcmpiW(has, WINDOWS_3MF) && !(k && !lstrcmpiW(has, WINDOWS_PICTURES)))
                return true;
        }
    return false;
}

// How many of the extensions (pictures', or 3D models') have GVG's thumbnails under root; *of: of how many
static int thumbs_count(HKEY root, bool pictures, int *of)
{
    int n = 0;
    *of = 0;
    for (size_t i = 0; i < ARRAY_COUNT(thumb_kinds); i++) {
        if ((thumb_kinds[i].digit == THUMBS_PICTURE || thumb_kinds[i].digit == THUMBS_SVG) != pictures)
            continue;
        ++*of;
        wchar_t key[128], id[64], has[64];
        thumbs_class(&thumb_kinds[i], id, ARRAY_COUNT(id));
        join(key, ARRAY_COUNT(key), L"Software\\Classes\\", thumb_kinds[i].ext, L"\\ShellEx\\" THUMBS_HANDLER);
        get_string(root, key, NULL, has, ARRAY_COUNT(has));
        n += !lstrcmpiW(has, id);
    }
    return n;
}

static void log_thumbs(HKEY root)
{
    for (int pictures = 0; pictures < 2; pictures++) {
        const char *what = pictures ? "pictures" : "3D models";
        int of, n = thumbs_count(root, pictures != 0, &of);
        if (n == of)
            rt_log("thumbnails: File Explorer shows %s as they look (%d file types)", what, n);
        else
            rt_log("thumbnails: %d of the %d kinds of %s; the others have another program's, or couldn't be set up", n, of, what);
    }
}

static bool write_thumbs(HKEY root, const wchar_t *exe)
{
    wchar_t dll[MAX_PATH], key[128], id[64];
    if (!thumbs_path(exe, dll) || !put_thumbs_dll(dll))
        return false;
    bool ok = true;
    for (size_t i = 0; ok && i < ARRAY_COUNT(thumb_kinds); i++) {
        thumbs_class(&thumb_kinds[i], id, ARRAY_COUNT(id));
        join(key, ARRAY_COUNT(key), L"Software\\Classes\\CLSID\\", id, NULL);
        ok = set_string(root, key, NULL, APP_NAME_W L" thumbnails") && set_string(root, key, THUMBS_PLAYER, exe);
        join(key, ARRAY_COUNT(key), L"Software\\Classes\\CLSID\\", id, L"\\InprocServer32");
        ok = ok && set_string(root, key, NULL, dll) && set_string(root, key, L"ThreadingModel", L"Both");
        join(key, ARRAY_COUNT(key), L"Software\\Classes\\", thumb_kinds[i].ext, L"\\ShellEx\\" THUMBS_HANDLER);
        if (ok && !thumbs_taken(root, &thumb_kinds[i], id))
            ok = set_string(root, key, NULL, id);
    }
    return ok;
}

// All of that gone from root, with the DLL it names; keep: but not this one
static void delete_thumbs(HKEY root, const wchar_t *keep)
{
    wchar_t dll[MAX_PATH] = L"", key[128], id[64], has[64], windows[128];
    for (size_t i = 0; i < ARRAY_COUNT(thumb_kinds); i++) {
        thumbs_class(&thumb_kinds[i], id, ARRAY_COUNT(id));
        join(key, ARRAY_COUNT(key), L"Software\\Classes\\", thumb_kinds[i].ext, L"\\ShellEx\\" THUMBS_HANDLER);
        get_string(root, key, NULL, has, ARRAY_COUNT(has));
        get_string(root, L"Software\\Classes\\CLSID\\" WINDOWS_3MF, NULL, windows, ARRAY_COUNT(windows));
        if (!lstrcmpiW(has, id) && windows[0] && !lstrcmpiW(thumb_kinds[i].ext, L".3mf")) {
            set_string(root, key, NULL, WINDOWS_3MF);
        } else if (!lstrcmpiW(has, id)) {
            RegDeleteTreeW(root, key);
            join(key, ARRAY_COUNT(key), L"Software\\Classes\\", thumb_kinds[i].ext, L"\\ShellEx");
            RegDeleteKeyW(root, key); // (if there's nothing else in it)
        }
        if (!dll[0]) {
            join(key, ARRAY_COUNT(key), L"Software\\Classes\\CLSID\\", id, L"\\InprocServer32");
            get_string(root, key, NULL, dll, ARRAY_COUNT(dll));
        }
        join(key, ARRAY_COUNT(key), L"Software\\Classes\\CLSID\\", id, NULL);
        RegDeleteTreeW(root, key);
    }
    if (dll[0] && !lstrcmpiW(rt_path_filename(dll), THUMBS_DLL) && (!keep || lstrcmpiW(dll, keep)))
        take_away(dll);
}

// ---------------------------------------------------------------------------

// The registration (see the top) of exe under root
static bool write_registration(HKEY root, const wchar_t *exe)
{
    wchar_t quoted[MAX_PATH + 8], command[MAX_PATH + 16], icon[MAX_PATH + 8], key[128];
    join(quoted, ARRAY_COUNT(quoted), L"\"", exe, L"\"");
    join(command, ARRAY_COUNT(command), quoted, L" \"%1\"", NULL);
    join(icon, ARRAY_COUNT(icon), quoted, L",0", NULL);
    bool ok = set_string(root, CAPS_KEY, L"ApplicationName", APP_NAME_W)
           && set_string(root, CAPS_KEY, L"ApplicationDescription",
                         L"Plays video and audio files, and shows pictures and 3D models.")
           && set_string(root, CAPS_KEY, L"ApplicationIcon", icon)
           && set_string(root, L"Software\\RegisteredApplications", APP_NAME_W, CAPS_KEY);
    for (size_t k = 0; ok && k < ARRAY_COUNT(kinds); k++) {
        const struct FileKind *f = &kinds[k];
        join(key, ARRAY_COUNT(key), L"Software\\Classes\\", f->progid, NULL);
        ok = set_string(root, key, NULL, f->name);
        join(key, ARRAY_COUNT(key), L"Software\\Classes\\", f->progid, L"\\DefaultIcon");
        ok = ok && set_string(root, key, NULL, icon);
        join(key, ARRAY_COUNT(key), L"Software\\Classes\\", f->progid, L"\\shell\\open\\command");
        ok = ok && set_string(root, key, NULL, command);
        for (size_t i = 0; ok && i < f->n; i++) {
            join(key, ARRAY_COUNT(key), L"Software\\Classes\\", f->exts[i], L"\\OpenWithProgids");
            ok = set_string(root, CAPS_KEY L"\\FileAssociations", f->exts[i], f->progid)
              && set_string(root, key, f->progid, L"");
        }
    }
    if (ok)
        write_thumbs(root, exe); // (without them, the rest still holds: log_thumbs says so)
    return ok;
}

// keep: a thumbnail DLL to leave where it is, or NULL
static void delete_registration(HKEY root, const wchar_t *keep)
{
    wchar_t key[128];
    delete_thumbs(root, keep);
    RegDeleteTreeW(root, APP_KEY);
    RegDeleteKeyValueW(root, L"Software\\RegisteredApplications", APP_NAME_W);
    for (size_t k = 0; k < ARRAY_COUNT(kinds); k++) {
        const struct FileKind *f = &kinds[k];
        join(key, ARRAY_COUNT(key), L"Software\\Classes\\", f->progid, NULL);
        RegDeleteTreeW(root, key);
        for (size_t i = 0; i < f->n; i++) {
            join(key, ARRAY_COUNT(key), L"Software\\Classes\\", f->exts[i], L"\\OpenWithProgids");
            RegDeleteKeyValueW(root, key, f->progid);
        }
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
    size_t n = 0;
    for (size_t k = 0; k < ARRAY_COUNT(kinds); k++)
        n += kinds[k].n;
    rt_log("register: GVG Player can open %d file types (%ls); to make it the default for them: Settings > "
           "Apps > Default apps > GVG Player", (int)n, exe);
    log_thumbs(HKEY_CURRENT_USER);
    open_default_apps(false);
    return 0;
}

int assoc_unregister(void)
{
    wchar_t dir[MAX_PATH], exe[MAX_PATH], dll[MAX_PATH];
    bool installed = install_paths(dir, exe) && thumbs_path(exe, dll); // (the installed copy's stays)
    delete_registration(HKEY_CURRENT_USER, installed ? dll : NULL);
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

static DWORD install_as_admin(void)
{
    wchar_t self[MAX_PATH], dir[MAX_PATH], exe[MAX_PATH], dll[MAX_PATH], quoted[MAX_PATH + 8], icon[MAX_PATH + 8],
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
    bool ok = write_registration(HKEY_LOCAL_MACHINE, exe);
    DWORD kb = GetFileAttributesExW(exe, GetFileExInfoStandard, &fa) ? fa.nFileSizeLow / 1024 + 1 : 0;
    if (thumbs_path(exe, dll) && GetFileAttributesExW(dll, GetFileExInfoStandard, &fa))
        kb += fa.nFileSizeLow / 1024 + 1;
    ok = ok && set_string(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, L"DisplayName", APP_NAME_W)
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
    delete_registration(HKEY_LOCAL_MACHINE, NULL);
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
        wchar_t dll[MAX_PATH];
        delete_registration(HKEY_CURRENT_USER, thumbs_path(exe, dll) ? dll : NULL); // this user's own would win over the
                                                                                     // machine's
        rt_log("install: GVG Player is in %ls for every user; each can make it the default in Settings > Apps > "
               "Default apps > GVG Player", dir);
        log_thumbs(HKEY_LOCAL_MACHINE);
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
