// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// thumbs.c - gvg-thumbnails.dll: File Explorer's thumbnails of 3D models and drawings, and of the pictures Windows has
// none for. Windows asks a COM class for each (IThumbnailProvider), handing it the file's contents
// (IInitializeWithStream), and runs it in a process of its own (dllhost.exe), so that nothing a file does can reach
// Explorer. It can't see the files beside a model that way: an OBJ's materials, which are in a file of their own, and
// pictures that aren't inside the model don't show.
//
// The model is read and drawn by the player's own code (model.c, modelview.c), with Windows' software Direct3D (WARP):
// small pictures don't need the graphics card, and whatever's wrong with its driver doesn't matter then.
//
// Pictures are decoded by the player's code too (thumbpic.c); SVG, which Direct2D draws, by a gvg.exe run for each
// (svgproc.c), so that one which would keep it busy for ever can be stopped.
//
// gvg.exe carries this DLL inside it and writes it out beside itself when it registers (assoc.c).
#include "thumbs.h"
#include "modelview.h"
#include "thumbpic.h"
#include "svgproc.h"
#include <d3d11.h>
#include <propsys.h>
#include <thumbcache.h>

#define MAX_BYTES ((uint64_t)256 << 20) // larger files keep their icon: a folder of them would fill the memory
#define BIG_BYTES ((uint64_t)16 << 20)  // of those larger than this, one at a time
#define FAILED_EXTRACTION ((HRESULT)0x8004B200) // WTS_E_FAILEDEXTRACTION

// (IUnknown's and IClassFactory's are in both compilers' libraries, these aren't)
static const IID iid_thumbnail_provider = { 0xe357fccd, 0xa995, 0x4576, { 0xb0, 0x1f, 0x23, 0x46, 0x30, 0x15, 0x4e, 0x96 } };
static const IID iid_initialize_with_stream = { 0xb824b49d, 0x22ac, 0x4161, { 0xac, 0x8a, 0x99, 0x16, 0xe8, 0xfa, 0x3f, 0x7f } };

static volatile LONG objects; // in use: while there are any, the DLL stays
static HINSTANCE self;
static SRWLOCK big_lock = SRWLOCK_INIT;
static volatile LONG big_owner; // the thread that has it

void thumbs_one_at_a_time(void)
{
    LONG me = (LONG)GetCurrentThreadId();
    if (big_owner != me) {
        AcquireSRWLockExclusive(&big_lock);
        big_owner = me;
    }
}

static void done_with_large(void)
{
    if (big_owner == (LONG)GetCurrentThreadId()) {
        big_owner = 0;
        ReleaseSRWLockExclusive(&big_lock);
    }
}

typedef struct Thumb {
    IInitializeWithStream init;
    IThumbnailProvider provider;
    volatile LONG refs;
    const ThumbKind *kind;
    IStream *stream;
} Thumb;

static void class_text(const ThumbKind *k, wchar_t out[40])
{
    wchar_t end[3] = { k->digit, L'}', 0 };
    lstrcpyW(out, THUMBS_CLASS_ROOT);
    lstrcatW(out, end);
}

static Thumb *of_provider(IThumbnailProvider *p)
{
    return (Thumb *)((char *)p - offsetof(Thumb, provider));
}

// ---------------------------------------------------------------------------
// The picture

// All of the stream (rt_alloc'd); NULL if it's empty, too big or can't be read
static uint8_t *read_stream(IStream *s, size_t *size)
{
    STATSTG st;
    memset(&st, 0, sizeof(st));
    if (FAILED(IStream_Stat(s, &st, STATFLAG_NONAME)) || !st.cbSize.QuadPart || st.cbSize.QuadPart > MAX_BYTES)
        return NULL;
    size_t n = (size_t)st.cbSize.QuadPart, got = 0;
    uint8_t *d = rt_alloc(n);
    while (d && got < n) {
        ULONG part = 0, want = (ULONG)RT_MIN(n - got, (size_t)4 << 20);
        if (FAILED(IStream_Read(s, d + got, want, &part)) || !part)
            break;
        got += part;
    }
    if (d && got < n) {
        rt_free(d);
        return NULL;
    }
    *size = n;
    return d;
}

// The picture as a bitmap for File Explorer, which takes colours as they are, not times their alpha (as Windows' own
// thumbnails of PNGs come; times it, what's half see-through is drawn darker than it is)
static HBITMAP to_bitmap(const ModelPicture *p)
{
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = (LONG)p->width;
    bi.bmiHeader.biHeight = -(LONG)p->height; // (rows from the top)
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP b = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!b)
        return NULL;
    size_t n = (size_t)p->width * p->height;
    memcpy(bits, p->pixels, n * 4);
    uint8_t *px = bits;
    for (size_t i = 0; p->clear && i < n; i++, px += 4)
        for (uint32_t c = 0, a = px[3]; c < 3 && a && a < 255; c++)
            px[c] = (uint8_t)RT_MIN((px[c] * 255u + a / 2) / a, 255u);
    return b;
}

static HRESULT finish(const ModelPicture *p, HBITMAP *bitmap, WTS_ALPHATYPE *alpha)
{
    *bitmap = to_bitmap(p);
    *alpha = p->clear ? WTSAT_ARGB : WTSAT_RGB;
    return *bitmap ? S_OK : E_OUTOFMEMORY;
}

// The gvg.exe to draw SVGs with, the one this DLL came out of: in its folder, by the name it registered with (assoc.c)
static bool find_gvg(const ThumbKind *k, wchar_t *exe, DWORD cap)
{
    wchar_t here[MAX_PATH], key[64] = L"CLSID\\";
    DWORD n = GetModuleFileNameW(self, here, ARRAY_COUNT(here)), size = cap * sizeof(wchar_t);
    size_t dir = (size_t)(rt_path_filename(here) - here);
    if (!n || n >= ARRAY_COUNT(here) || dir + 8 > cap)
        return false;
    class_text(k, key + 6);
    if (RegGetValueW(HKEY_CLASSES_ROOT, key, THUMBS_PLAYER, RRF_RT_REG_SZ, NULL, exe, &size) == ERROR_SUCCESS
        && (size_t)(rt_path_filename(exe) - exe) == dir
        && CompareStringOrdinal(exe, (int)dir, here, (int)dir, TRUE) == CSTR_EQUAL
        && GetFileAttributesW(exe) != INVALID_FILE_ATTRIBUTES)
        return true;
    memcpy(exe, here, dir * sizeof(wchar_t));
    lstrcpyW(exe + dir, L"gvg.exe");
    return GetFileAttributesW(exe) != INVALID_FILE_ATTRIBUTES;
}

static HRESULT draw_svg(const ThumbKind *k, IStream *stream, UINT cx, HBITMAP *bitmap, WTS_ALPHATYPE *alpha)
{
    wchar_t exe[MAX_PATH];
    size_t size = 0;
    uint8_t *d = find_gvg(k, exe, ARRAY_COUNT(exe)) ? read_stream(stream, &size) : NULL;
    if (!d)
        return FAILED_EXTRACTION;
    SvgProc s;
    HRESULT hr = FAILED_EXTRACTION;
    if (svgproc_draw(exe, d, size, cx, &s) == SVGPROC_DRAWN) {
        ModelPicture p = { (uint32_t *)s.pixels, s.width, s.height, s.clear };
        hr = finish(&p, bitmap, alpha);
    }
    svgproc_free(&s);
    rt_free(d);
    return hr;
}

static HRESULT draw_picture(IStream *stream, UINT cx, HBITMAP *bitmap, WTS_ALPHATYPE *alpha)
{
    size_t size = 0;
    uint8_t *d = read_stream(stream, &size);
    ModelPicture p;
    HRESULT hr = FAILED_EXTRACTION;
    if (d && thumb_picture(d, size, cx, &p)) {
        hr = finish(&p, bitmap, alpha);
        rt_free(p.pixels);
    }
    rt_free(d);
    return hr;
}

static HRESULT draw_model(const ThumbKind *k, IStream *stream, UINT cx, HBITMAP *bitmap, WTS_ALPHATYPE *alpha)
{
    wchar_t name[16] = L"x";
    size_t size = 0;
    uint8_t *d = read_stream(stream, &size); // (the view's, once it has it)
    if (!d)
        return FAILED_EXTRACTION;
    lstrcatW(name, k->ext);
    Renderer r;
    memset(&r, 0, sizeof(r));
    HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0,
                                   D3D11_SDK_VERSION, &r.device, NULL, &r.ctx);
    if (FAILED(hr)) {
        rt_free(d);
        return hr;
    }
    hr = FAILED_EXTRACTION;
    ModelView *v = modelview_open_data(&r, name, d, size);
    ModelPicture p = { 0 };
    if (v && modelview_wait(v, THUMBS_MS) && modelview_state(v, &r) == MODEL_READY && modelview_picture(v, &r, cx, &p)) {
        hr = finish(&p, bitmap, alpha);
        rt_free(p.pixels);
    }
    modelview_close(v);
    SAFE_RELEASE(r.ctx);
    SAFE_RELEASE(r.device);
    return hr;
}

// ---------------------------------------------------------------------------
// The object

static HRESULT query(Thumb *t, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &iid_initialize_with_stream))
        *out = &t->init;
    else if (IsEqualIID(iid, &iid_thumbnail_provider))
        *out = &t->provider;
    else
        return E_NOINTERFACE;
    InterlockedIncrement(&t->refs);
    return S_OK;
}

static ULONG release(Thumb *t)
{
    LONG n = InterlockedDecrement(&t->refs);
    if (!n) {
        SAFE_RELEASE(t->stream);
        rt_free(t);
        InterlockedDecrement(&objects);
    }
    return (ULONG)n;
}

static HRESULT STDMETHODCALLTYPE init_query(IInitializeWithStream *p, REFIID iid, void **out)
{
    return query((Thumb *)p, iid, out);
}

static ULONG STDMETHODCALLTYPE init_addref(IInitializeWithStream *p)
{
    return (ULONG)InterlockedIncrement(&((Thumb *)p)->refs);
}

static ULONG STDMETHODCALLTYPE init_release(IInitializeWithStream *p)
{
    return release((Thumb *)p);
}

static HRESULT STDMETHODCALLTYPE init_initialize(IInitializeWithStream *p, IStream *stream, DWORD mode)
{
    Thumb *t = (Thumb *)p;
    (void)mode;
    if (!stream)
        return E_INVALIDARG;
    if (t->stream)
        return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
    IStream_AddRef(stream);
    t->stream = stream;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE provider_query(IThumbnailProvider *p, REFIID iid, void **out)
{
    return query(of_provider(p), iid, out);
}

static ULONG STDMETHODCALLTYPE provider_addref(IThumbnailProvider *p)
{
    return (ULONG)InterlockedIncrement(&of_provider(p)->refs);
}

static ULONG STDMETHODCALLTYPE provider_release(IThumbnailProvider *p)
{
    return release(of_provider(p));
}

static HRESULT STDMETHODCALLTYPE provider_get(IThumbnailProvider *p, UINT cx, HBITMAP *bitmap, WTS_ALPHATYPE *alpha)
{
    Thumb *t = of_provider(p);
    if (!bitmap || !alpha)
        return E_POINTER;
    *bitmap = NULL;
    *alpha = WTSAT_UNKNOWN;
    if (!t->stream || !cx)
        return E_UNEXPECTED;
    LARGE_INTEGER start = { 0 };
    STATSTG st;
    memset(&st, 0, sizeof(st));
    if (FAILED(IStream_Stat(t->stream, &st, STATFLAG_NONAME)) || FAILED(IStream_Seek(t->stream, start, STREAM_SEEK_SET, NULL)))
        return FAILED_EXTRACTION;
    if (st.cbSize.QuadPart > BIG_BYTES)
        thumbs_one_at_a_time();
    cx = RT_CLAMP(cx, 16u, 2560u);
    HRESULT hr = t->kind->digit == THUMBS_SVG       ? draw_svg(t->kind, t->stream, cx, bitmap, alpha)
               : t->kind->digit == THUMBS_PICTURE ? draw_picture(t->stream, cx, bitmap, alpha)
                                                  : draw_model(t->kind, t->stream, cx, bitmap, alpha);
    done_with_large();
    return hr;
}

static const IInitializeWithStreamVtbl init_vtbl = { init_query, init_addref, init_release, init_initialize };
static const IThumbnailProviderVtbl provider_vtbl = { provider_query, provider_addref, provider_release, provider_get };

// ---------------------------------------------------------------------------
// Its class object (one for each format, there as long as the DLL is) and what COM calls

static HRESULT STDMETHODCALLTYPE factory_query(IClassFactory *p, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IClassFactory))
        return E_NOINTERFACE;
    InterlockedIncrement(&objects);
    *out = p;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE factory_addref(IClassFactory *p)
{
    (void)p;
    InterlockedIncrement(&objects);
    return 2;
}

static ULONG STDMETHODCALLTYPE factory_release(IClassFactory *p)
{
    (void)p;
    InterlockedDecrement(&objects);
    return 1;
}

static HRESULT STDMETHODCALLTYPE factory_create(IClassFactory *p, IUnknown *outer, REFIID iid, void **out);

static HRESULT STDMETHODCALLTYPE factory_lock(IClassFactory *p, BOOL lock)
{
    (void)p;
    if (lock)
        InterlockedIncrement(&objects);
    else
        InterlockedDecrement(&objects);
    return S_OK;
}

static const IClassFactoryVtbl factory_vtbl = { factory_query, factory_addref, factory_release, factory_create, factory_lock };
static IClassFactory factories[ARRAY_COUNT(thumb_kinds)]; // (thumb_kinds' order; DllEntry gives them their functions)

static HRESULT STDMETHODCALLTYPE factory_create(IClassFactory *p, IUnknown *outer, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    Thumb *t = rt_alloc(sizeof(*t));
    if (!t)
        return E_OUTOFMEMORY;
    InterlockedIncrement(&objects);
    t->init.lpVtbl = (IInitializeWithStreamVtbl *)&init_vtbl;
    t->provider.lpVtbl = (IThumbnailProviderVtbl *)&provider_vtbl;
    t->refs = 1;
    t->kind = &thumb_kinds[p - factories];
    HRESULT hr = query(t, iid, out);
    release(t);
    return hr;
}

#ifdef _MSC_VER // (declared in the SDK's headers without dllexport)
#pragma comment(linker, "/export:DllGetClassObject,PRIVATE")
#pragma comment(linker, "/export:DllCanUnloadNow,PRIVATE")
#define EXPORTED
#else
#define EXPORTED __attribute__((dllexport))
#endif

EXPORTED HRESULT STDAPICALLTYPE DllGetClassObject(REFCLSID clsid, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    for (size_t i = 0; i < ARRAY_COUNT(thumb_kinds); i++) {
        wchar_t text[40];
        CLSID id;
        class_text(&thumb_kinds[i], text);
        if (SUCCEEDED(CLSIDFromString(text, &id)) && IsEqualCLSID(clsid, &id))
            return factory_query(&factories[i], iid, out);
    }
    return CLASS_E_CLASSNOTAVAILABLE;
}

EXPORTED HRESULT STDAPICALLTYPE DllCanUnloadNow(void)
{
    return InterlockedCompareExchange(&objects, 0, 0) ? S_FALSE : S_OK;
}

BOOL WINAPI DllEntry(HINSTANCE h, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        self = h;
        DisableThreadLibraryCalls(h);
        rt_init();
        for (size_t i = 0; i < ARRAY_COUNT(factories); i++)
            factories[i].lpVtbl = (IClassFactoryVtbl *)&factory_vtbl;
    }
    return TRUE;
}
