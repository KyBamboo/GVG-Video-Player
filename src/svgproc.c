// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// svgproc.c - see svgproc.h. The two processes share a piece of memory, which the new one inherits the handle of (and no
// other): what's asked for, the file, then the picture.
#include "svgproc.h"
#ifndef GVG_THUMBS
#include "svg.h"
#include "thumbpic.h"
#endif

#define VERSION 1
#define MAX_SIDE 4096 // (svg_draw's largest)
#define STACK ((SIZE_T)64 << 20) // of the thread that draws
#define MEMORY_DRAWING ((SIZE_T)4 << 30)   // the most the process may take
#define MEMORY_THUMBNAIL ((SIZE_T)1 << 30) // (File Explorer asks for several at a time)

typedef struct Share {
    uint32_t version, max; // (max: svgproc_draw's)
    uint64_t size;         // the file's, which is right after this
    uint32_t width, height, clear;
    uint32_t done; // 1 drawn, 2 refused
    char text[160];
} Share;

// Where the picture starts, or with side the size of all of it
static uint64_t share_size(uint64_t size, uint32_t side)
{
    return ((sizeof(Share) + size + 15) & ~(uint64_t)15) + (uint64_t)side * side * 4;
}

static HANDLE volatile stop_event;

void svgproc_stop(bool stop)
{
    if (!stop_event)
        stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (stop_event && stop)
        SetEvent(stop_event);
    else if (stop_event)
        ResetEvent(stop_event);
}

// A job that ends its processes when its last handle goes (if this process is ended, too), and limits their memory
static HANDLE make_job(SIZE_T memory)
{
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit;
    memset(&limit, 0, sizeof(limit));
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limit.ProcessMemoryLimit = memory;
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (job)
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof(limit));
    return job;
}

static SvgProcResult run(const wchar_t *exe, HANDLE memory, bool thumbnail)
{
    wchar_t command[4200], number[24];
    size_t at = ARRAY_COUNT(number) - 1;
    if (rt_wcslen(exe) > 4096)
        return SVGPROC_NO_PROCESS;
    number[at] = 0;
    for (uint64_t v = (uint64_t)(uintptr_t)memory; v || !number[at]; v /= 10)
        number[--at] = (wchar_t)(L'0' + v % 10);
    lstrcpyW(command, L"\"");
    lstrcatW(command, exe);
    lstrcatW(command, L"\" " SVGPROC_ARG L" ");
    lstrcatW(command, number + at);
    uint64_t room[32];
    SIZE_T need = sizeof(room);
    STARTUPINFOEXW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_FORCEOFFFEEDBACK;
    si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)room;
    if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &need))
        return SVGPROC_NO_PROCESS;
    bool ok = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &memory, sizeof(memory), NULL, NULL)
           && CreateProcessW(exe, command, NULL, NULL, TRUE,
                             EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | (thumbnail ? BELOW_NORMAL_PRIORITY_CLASS : 0),
                             NULL, NULL, &si.StartupInfo, &pi);
    DeleteProcThreadAttributeList(si.lpAttributeList);
    if (!ok)
        return SVGPROC_NO_PROCESS;
    HANDLE job = make_job(thumbnail ? MEMORY_THUMBNAIL : MEMORY_DRAWING);
    if (job)
        AssignProcessToJobObject(job, pi.hProcess); // (if it can't be, the process still ends itself in time)
    ResumeThread(pi.hThread);
    HANDLE wait[2] = { pi.hProcess, stop_event };
    DWORD code = 1, woke = WaitForMultipleObjects(stop_event ? 2 : 1, wait, FALSE, SVGPROC_MS);
    SvgProcResult r = woke == WAIT_OBJECT_0 ? SVGPROC_DRAWN : woke == WAIT_OBJECT_0 + 1 ? SVGPROC_STOPPED : SVGPROC_TOO_LONG;
    if (r != SVGPROC_DRAWN)
        TerminateProcess(pi.hProcess, 1);
    else if (!GetExitCodeProcess(pi.hProcess, &code) || code) // (it fell over: for want of memory, most likely)
        r = SVGPROC_TOO_LONG;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (job)
        CloseHandle(job);
    return r;
}

SvgProcResult svgproc_draw(const wchar_t *exe, const uint8_t *data, size_t size, uint32_t max, SvgProc *out)
{
    memset(out, 0, sizeof(*out));
    out->text = "";
    uint64_t total = share_size(size, max ? max : MAX_SIDE);
    SECURITY_ATTRIBUTES inherited = { sizeof(inherited), NULL, TRUE };
    out->memory = CreateFileMappingW(INVALID_HANDLE_VALUE, &inherited, PAGE_READWRITE, (DWORD)(total >> 32), (DWORD)total, NULL);
    Share *s = out->memory ? MapViewOfFile(out->memory, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0) : NULL;
    out->share = s;
    if (!s || max > MAX_SIDE)
        return SVGPROC_NO_PROCESS;
    s->version = VERSION, s->max = max, s->size = size;
    memcpy(s + 1, data, size);
    SvgProcResult r = run(exe, out->memory, max != 0);
    if (r != SVGPROC_DRAWN)
        return r;
    uint32_t side = max ? max : MAX_SIDE;
    s->text[sizeof(s->text) - 1] = 0;
    out->text = s->text;
    out->width = s->width, out->height = s->height, out->clear = s->clear != 0;
    out->pixels = (const uint8_t *)s + share_size(size, 0);
    if (s->done != 1 || !out->width || !out->height || out->width > side || out->height > side)
        return SVGPROC_REFUSED;
    return SVGPROC_DRAWN;
}

void svgproc_free(SvgProc *p)
{
    if (p->share)
        UnmapViewOfFile(p->share);
    if (p->memory)
        CloseHandle(p->memory);
    memset(p, 0, sizeof(*p));
}

#ifndef GVG_THUMBS

static DWORD WINAPI give_up(void *unused)
{
    (void)unused;
    Sleep(SVGPROC_MS + 1000);
    TerminateProcess(GetCurrentProcess(), 1);
    return 0;
}

static DWORD WINAPI draw_it(void *share)
{
    Share *s = share;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    const uint8_t *data = (const uint8_t *)(s + 1);
    uint8_t *to = (uint8_t *)s + share_size(s->size, 0);
    svg_draw_here();
    s->done = 2;
    if (s->max) {
        ModelPicture p;
        if (!thumb_picture(data, (size_t)s->size, s->max, &p))
            return 0;
        memcpy(to, p.pixels, (size_t)p.width * p.height * 4);
        s->width = p.width, s->height = p.height, s->clear = p.clear;
    } else {
        RasterImage r;
        if (!svg_decode(data, (size_t)s->size, &r, s->text, sizeof(s->text)))
            return 0;
        memcpy(to, r.pixels, (size_t)r.width * r.height * 4);
        s->width = r.width, s->height = r.height;
        rt_strcpy(s->text, sizeof(s->text), r.what);
    }
    s->done = 1;
    return 0;
}

// gvg --draw-svg HANDLE
int svgproc_main(int argc, wchar_t **argv)
{
    uint64_t handle = 0;
    for (const wchar_t *p = argc > 2 ? argv[2] : L""; *p >= L'0' && *p <= L'9'; p++)
        handle = handle * 10 + (uint64_t)(*p - L'0');
    Share *s = handle ? MapViewOfFile((HANDLE)(uintptr_t)handle, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0) : NULL;
    MEMORY_BASIC_INFORMATION mem;
    if (!s || !VirtualQuery(s, &mem, sizeof(mem)) || mem.RegionSize < sizeof(*s) || s->version != VERSION || s->max > MAX_SIDE
        || s->size > mem.RegionSize || share_size(s->size, s->max ? s->max : MAX_SIDE) > mem.RegionSize)
        return 1;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (!CreateThread(NULL, 0, give_up, NULL, 0, NULL)) // (in case whoever started it is gone)
        return 1;
    // (Direct2D goes into what's used by what's used by ..., and svgeffect.c into masks within masks: each on the stack)
    HANDLE t = CreateThread(NULL, STACK, draw_it, s, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    DWORD code = 1;
    if (!t || WaitForSingleObject(t, INFINITE) != WAIT_OBJECT_0 || !GetExitCodeThread(t, &code))
        return 1;
    return (int)code;
}

#endif
