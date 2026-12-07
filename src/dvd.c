// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Kyle Tucker. See LICENSE.
// dvd.c - DVD-Video's navigation files: the video manager (VIDEO_TS.IFO: its title search pointers), a title set's
// information (VTS_nn_0.IFO: the titles' parts, the program chains with their programs and cells, the audio and
// subpicture streams' attributes), and the title set's VOB files. When an IFO file can't be read its backup (.BUP)
// is. A title plays its program chains' cells in order; of an angle block only the first cell, the first angle.
//
// Layouts (big-endian; sector pointers count 2048-byte sectors from the file's start):
//   VMG: "DVDVIDEO-VMG"; 0xC4 the title search pointer table: titles (2), 2 reserved, end (4), then 12 bytes a
//        title: playback type, angles, parts (2), parental mask (2), title set, its title number in the set, the
//        set's first sector (4).
//   VTS: "DVDVIDEO-VTS"; 0xC8 the part-of-title table (titles (2), 2, end (4), an offset (4) a title to its parts:
//        program chain (2) and program (2) each); 0xCC the program chain table (chains (2), 2, end (4), then 8 bytes
//        a chain: category (4), offset (4)); 0x202 the audio streams (2) and their attributes, 8 bytes each from
//        0x204 (coding in the first byte's top 3 bits: 0 AC-3, 2 and 3 MPEG audio, 4 LPCM, 6 DTS; channels - 1 in
//        the second's low 3; the language, 2 letters, in the third and fourth when the first's bits 3-2 are 1; the
//        code extension in the sixth); 0x254 the subpicture streams (2), 6 bytes each from 0x256 (language at 2).
//   PGC: programs at 2, cells at 3, playback time (4) at 4, the audio streams' control (2 each, bit 15: there,
//        bits 10-8 the stream number) at 0x0C, the program map's offset (2) at 0xE6 (a byte a program: its first
//        cell), the cells' playback information's at 0xE8 (24 bytes a cell: category (4), playback time (4), first
//        sector (4), first interleaved unit's end (4), last VOBU's start (4) and end (4)).
//   Cell category, first byte: block mode (2 bits: 1 first, 2 inside, 3 last), block type (2: 1 angle), seamless,
//        interleaved, STC discontinuity, seamless angle change.
//   Times are BCD hours, minutes, seconds and frames, the frames' byte's top 2 bits the rate (1: 25, 3: 30000/1001).
#include "dvd.h"
#include "picsub.h"

static int chosen_title;

void dvd_set_title(int title)
{
    chosen_title = title > 0 ? title : 0;
}

int dvd_chosen_title(void)
{
    return chosen_title;
}

static uint32_t be16(const uint8_t *p)
{
    return (uint32_t)p[0] << 8 | p[1];
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static int bcd(uint8_t b)
{
    return (b >> 4) * 10 + (b & 15);
}

// A BCD playback time, 100 ns
static int64_t dvd_time(const uint8_t *p)
{
    int64_t s = (int64_t)bcd(p[0]) * 3600 + bcd(p[1]) * 60 + bcd(p[2]);
    int f = bcd(p[3] & 0x3f), rate = p[3] >> 6;
    int64_t t = s * HNS_PER_SEC;
    if (rate == 1)
        t += f * HNS_PER_SEC / 25;
    else if (rate == 3)
        t += rt_muldiv64(f, HNS_PER_SEC * 1001, 30000);
    return t;
}

static size_t wlen(const wchar_t *s)
{
    return rt_wcslen(s);
}

// dir + "\" + name into out (MAX_PATH): false if too long
static bool join(wchar_t *out, const wchar_t *dir, const wchar_t *name)
{
    size_t a = wlen(dir), b = wlen(name);
    bool sep = a && dir[a - 1] != L'\\' && dir[a - 1] != L'/';
    if (a + sep + b + 1 > MAX_PATH)
        return false;
    memcpy(out, dir, a * sizeof(wchar_t));
    if (sep)
        out[a++] = L'\\';
    memcpy(out + a, name, (b + 1) * sizeof(wchar_t));
    return true;
}

static bool is_file(const wchar_t *p)
{
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool is_dir(const wchar_t *p)
{
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static wchar_t upper(wchar_t c)
{
    return c >= L'a' && c <= L'z' ? (wchar_t)(c - 32) : c;
}

// The name (case aside) matches a pattern where '#' is any digit
static bool name_is(const wchar_t *name, const wchar_t *pat)
{
    for (; *pat; name++, pat++)
        if (*pat == L'#' ? !(*name >= L'0' && *name <= L'9') : upper(*name) != *pat)
            return false;
    return !*name;
}

// The folder with VIDEO_TS.IFO, and the title set a VTS_nn_0.IFO path names (0: none)
static bool resolve(const wchar_t *path, wchar_t *dir, int *vts)
{
    wchar_t p[MAX_PATH];
    *vts = 0;
    if (wlen(path) >= MAX_PATH)
        return false;
    if (is_dir(path)) {
        if (join(p, path, L"VIDEO_TS\\VIDEO_TS.IFO") && (is_file(p) || (join(p, path, L"VIDEO_TS\\VIDEO_TS.BUP") && is_file(p))))
            return join(dir, path, L"VIDEO_TS");
        if (join(p, path, L"VIDEO_TS.IFO") && (is_file(p) || (join(p, path, L"VIDEO_TS.BUP") && is_file(p)))) {
            memcpy(dir, path, (wlen(path) + 1) * sizeof(wchar_t));
            return true;
        }
        return false;
    }
    const wchar_t *name = rt_path_filename(path);
    bool vmg = name_is(name, L"VIDEO_TS.IFO") || name_is(name, L"VIDEO_TS.BUP");
    bool set = name_is(name, L"VTS_##_0.IFO") || name_is(name, L"VTS_##_0.BUP");
    if (!(vmg || set) || !is_file(path))
        return false;
    size_t n = (size_t)(name - path);
    memcpy(dir, path, n * sizeof(wchar_t));
    dir[n] = 0;
    if (n && (dir[n - 1] == L'\\' || dir[n - 1] == L'/'))
        dir[n - 1] = 0;
    if (set)
        *vts = (name[4] - L'0') * 10 + (name[5] - L'0');
    return join(p, dir, L"VIDEO_TS.IFO") ? is_file(p) || (join(p, dir, L"VIDEO_TS.BUP") && is_file(p)) || set : false;
}

bool dvd_is_path(const wchar_t *path)
{
    wchar_t dir[MAX_PATH];
    int vts;
    return path && resolve(path, dir, &vts);
}

// A whole file, at most 64 MB
static uint8_t *read_all(const wchar_t *path, uint32_t *len)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return NULL;
    LARGE_INTEGER size;
    uint8_t *b = NULL;
    DWORD got = 0;
    if (GetFileSizeEx(f, &size) && size.QuadPart >= 2048 && size.QuadPart <= (64 << 20) &&
        (b = rt_alloc((size_t)size.QuadPart)) != NULL && ReadFile(f, b, (DWORD)size.QuadPart, &got, NULL) &&
        got == (DWORD)size.QuadPart) {
        *len = got;
    } else {
        rt_free(b);
        b = NULL;
    }
    CloseHandle(f);
    return b;
}

// An IFO file (base "VIDEO_TS" or "VTS_nn_0") whose first 12 bytes are id, or its backup
static uint8_t *read_ifo(const wchar_t *dir, const wchar_t *base, const char *id, uint32_t *len)
{
    static const wchar_t *ext[2] = { L".IFO", L".BUP" };
    for (int i = 0; i < 2; i++) {
        wchar_t name[32], p[MAX_PATH];
        size_t n = wlen(base);
        memcpy(name, base, n * sizeof(wchar_t));
        memcpy(name + n, ext[i], 5 * sizeof(wchar_t));
        if (!join(p, dir, name))
            return NULL;
        uint8_t *b = read_all(p, len);
        if (b && !memcmp(b, id, 12))
            return b;
        rt_free(b);
    }
    return NULL;
}

typedef struct Ifo {
    const uint8_t *b;
    uint32_t len;
} Ifo;

// n bytes at offset `at` are in the file
static bool has(const Ifo *f, uint32_t at, uint32_t n)
{
    return at <= f->len && n <= f->len - at;
}

// The PGC numbered pgcn (from 1): its offset in the file, 0 if none
static uint32_t pgc_at(const Ifo *f, uint32_t pgcn)
{
    uint32_t t = be32(f->b + 0xcc) * DVD_SECTOR;
    if (!has(f, t, 8) || pgcn < 1 || pgcn > be16(f->b + t) || !has(f, t + 8 + 8 * (pgcn - 1), 8))
        return 0;
    uint32_t at = t + be32(f->b + t + 8 + 8 * (pgcn - 1) + 4);
    return has(f, at, 0xec) ? at : 0;
}

// A title set's title (vts_ttn, from 1) into t: its chains' cells, chapters, time; false if it can't be read
static bool read_title(const Ifo *f, int vts_ttn, DvdTitle *t)
{
    const uint8_t *b = f->b;
    uint32_t ptt = be32(b + 0xc8) * DVD_SECTOR;
    if (!has(f, ptt, 8) || vts_ttn < 1 || (uint32_t)vts_ttn > be16(b + ptt) || !has(f, ptt + 8, 4 * be16(b + ptt)))
        return false;
    uint32_t n_titles = be16(b + ptt), from = ptt + be32(b + ptt + 8 + 4 * (uint32_t)(vts_ttn - 1));
    uint32_t to = (uint32_t)vts_ttn < n_titles ? ptt + be32(b + ptt + 8 + 4 * (uint32_t)vts_ttn) : ptt + be32(b + ptt + 4) + 1;
    if (to > f->len || from >= to)
        return false;
    int cap = 64, last_pgcn = -1;
    t->cell = rt_alloc((size_t)cap * sizeof(DvdCell));
    if (!t->cell)
        return false;
    t->ncells = t->nchapters = 0;
    t->duration = 0;
    int cell_base = 0; // where the chain last appended starts in t->cell
    for (uint32_t at = from; at + 4 <= to; at += 4) {
        uint32_t pgcn = be16(b + at), pgn = be16(b + at + 2), pgc = pgc_at(f, pgcn);
        if (!pgc)
            return false;
        uint32_t nprog = b[pgc + 2], ncell = b[pgc + 3], pmap = pgc + be16(b + pgc + 0xe6), cinfo = pgc + be16(b + pgc + 0xe8);
        if (!has(f, pmap, nprog) || !has(f, cinfo, 24 * ncell) || pgn < 1 || pgn > nprog)
            return false;
        if ((int)pgcn != last_pgcn) { // the chain's cells, angle blocks to their first cell
            last_pgcn = (int)pgcn;
            cell_base = t->ncells;
            for (uint32_t c = 0; c < ncell; c++) {
                const uint8_t *ci = b + cinfo + 24 * c;
                int mode = ci[0] >> 6, type = ci[0] >> 4 & 3;
                if (type == 1 && mode >= 2) { // a later angle of an angle block
                    t->angles = true;
                    continue;
                }
                if (t->ncells == cap) {
                    DvdCell *more = rt_realloc(t->cell, (size_t)cap * 2 * sizeof(DvdCell));
                    if (!more)
                        return false;
                    t->cell = more;
                    cap *= 2;
                }
                DvdCell *cell = &t->cell[t->ncells++];
                cell->first = be32(ci + 8);
                cell->last = be32(ci + 20);
                cell->duration = dvd_time(ci + 4);
                cell->restart = (ci[0] & 2) != 0;
                cell->interleaved = (ci[0] & 4) != 0;
                t->duration += cell->duration;
                if (cell->last < cell->first)
                    return false;
            }
        }
        // the chapter: where its program's first cell starts (cells of later angles don't count)
        uint32_t entry = b[pmap + pgn - 1];
        if (entry < 1 || entry > ncell)
            return false;
        int64_t when = 0;
        int k = cell_base;
        for (uint32_t c = 0; c + 1 < entry; c++) {
            const uint8_t *ci = b + cinfo + 24 * c;
            if ((ci[0] >> 4 & 3) == 1 && (ci[0] >> 6) >= 2)
                continue;
            k++;
        }
        for (int c = 0; c < k; c++)
            when += t->cell[c].duration;
        if (t->nchapters < DVD_MAX_CHAPTERS)
            t->chapter[t->nchapters++] = when;
    }
    return t->ncells > 0;
}

// The title set's streams, as its first title's chain lists them
static void read_streams(const Ifo *f, uint32_t pgcn, DvdTitle *t)
{
    const uint8_t *b = f->b;
    uint32_t pgc = pgc_at(f, pgcn);
    int na = (int)be16(b + 0x202);
    t->naudio = 0;
    for (int i = 0; i < 8 && i < na && pgc; i++) {
        uint32_t ctl = be16(b + pgc + 0x0c + 2 * (uint32_t)i);
        if (!(ctl & 0x8000))
            continue;
        const uint8_t *a = b + 0x204 + 8 * i;
        int mode = a[0] >> 5;
        DvdAudio *d = &t->audio[t->naudio];
        memset(d, 0, sizeof(*d));
        d->coding = mode == 0 ? DVD_AC3 : mode == 2 || mode == 3 ? DVD_MPEG : mode == 4 ? DVD_LPCM : mode == 6 ? DVD_DTS : -1;
        if (d->coding < 0)
            continue;
        d->stream = (int)(ctl >> 8 & 7);
        d->channels = (a[1] & 7) + 1;
        if ((a[0] >> 2 & 3) == 1 && a[2] >= 'a' && a[2] <= 'z' && a[3] >= 'a' && a[3] <= 'z')
            d->lang[0] = (char)a[2], d->lang[1] = (char)a[3];
        d->extension = a[5];
        t->naudio++;
    }
    // the video: its standard (bits 5-4: 0 525 lines, 1 625) and shape (3-2: 0 4:3, 3 16:9)
    t->pal = (b[0x200] >> 4 & 3) == 1;
    t->wide = (b[0x200] >> 2 & 3) == 3;
    // subpicture streams: the chain's control (bit 31: there; the stream for 4:3 in bits 28-24, for wide 20-16)
    int ns = (int)be16(b + 0x254);
    t->nsub = 0;
    for (int i = 0; i < 32 && i < ns && pgc; i++) {
        uint32_t ctl = be32(b + pgc + 0x1c + 4 * (uint32_t)i);
        if (!(ctl & 0x80000000u))
            continue;
        const uint8_t *s = b + 0x256 + 6 * i;
        int k = t->nsub++;
        char *l = t->sub_lang[k];
        l[0] = l[1] = l[2] = 0;
        if (s[2] >= 'a' && s[2] <= 'z' && s[3] >= 'a' && s[3] <= 'z')
            l[0] = (char)s[2], l[1] = (char)s[3];
        t->sub_stream[k] = (int)(t->wide ? ctl >> 16 & 31 : ctl >> 24 & 31);
        t->sub_ext[k] = s[5];
    }
    // the chain's palette: 16 entries of 0, Y, Cr, Cb
    for (int i = 0; i < 16 && pgc; i++) {
        const uint8_t *e = b + pgc + 0xa4 + 4 * i;
        t->palette[i] = picsub_rgb(e[1], e[3], e[2], false);
    }
}

// The title set's VOB files, VTS_nn_1.VOB on
static void find_vobs(const wchar_t *dir, int vts, DvdTitle *t)
{
    t->nvob = 0;
    for (int i = 1; i <= DVD_MAX_VOB; i++) {
        wchar_t name[16] = L"VTS_00_0.VOB", p[MAX_PATH];
        name[4] = (wchar_t)(L'0' + vts / 10), name[5] = (wchar_t)(L'0' + vts % 10), name[7] = (wchar_t)(L'0' + i);
        if (!join(p, dir, name))
            break;
        HANDLE f = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                               OPEN_EXISTING, 0, NULL);
        if (f == INVALID_HANDLE_VALUE)
            break;
        LARGE_INTEGER size;
        bool ok = GetFileSizeEx(f, &size) != 0;
        CloseHandle(f);
        if (!ok)
            break;
        memcpy(t->vob[t->nvob], p, (wlen(p) + 1) * sizeof(wchar_t));
        t->vob_sectors[t->nvob++] = (uint64_t)size.QuadPart / DVD_SECTOR;
    }
}

typedef struct TitleRef {
    int vts, ttn;
} TitleRef;

// The titles: from the video manager, or a title set's own when it's the one named (or the manager doesn't list
// it): their number (at most 100). *guessed: the set's titles 1 to 99, for the caller to stop at the first missing.
static int list_titles(const wchar_t *dir, int only_vts, TitleRef *refs, bool *guessed)
{
    int nref = 0;
    uint32_t vlen = 0;
    uint8_t *vmg = read_ifo(dir, L"VIDEO_TS", "DVDVIDEO-VMG", &vlen);
    *guessed = false;
    if (vmg) {
        Ifo v = { vmg, vlen };
        uint32_t tt = be32(vmg + 0xc4) * DVD_SECTOR;
        uint32_t n = has(&v, tt, 8) ? be16(vmg + tt) : 0;
        for (uint32_t i = 0; i < n && nref < 100 && has(&v, tt + 8 + 12 * i, 12); i++) {
            const uint8_t *e = vmg + tt + 8 + 12 * i;
            if (!only_vts || e[6] == only_vts)
                refs[nref++] = (TitleRef){ e[6], e[7] };
        }
        rt_free(vmg);
    }
    if (!nref && only_vts) { // (no manager to say)
        for (int i = 1; i <= 99 && nref < 100; i++)
            refs[nref++] = (TitleRef){ only_vts, i };
        *guessed = true;
    }
    return nref;
}

// A title's time and chapters into probe, from its title set's IFO (read once a set: *ifo keeps the last): false
// when the title can't be read
static bool probe_title(const wchar_t *dir, const TitleRef *ref, uint8_t **ifo, uint32_t *ilen, int *ifo_vts,
                        DvdTitle *probe)
{
    if (ref->vts != *ifo_vts) {
        rt_free(*ifo);
        wchar_t base[16] = L"VTS_00_0";
        base[4] = (wchar_t)(L'0' + ref->vts / 10), base[5] = (wchar_t)(L'0' + ref->vts % 10);
        *ifo = read_ifo(dir, base, "DVDVIDEO-VTS", ilen);
        *ifo_vts = *ifo ? ref->vts : 0;
    }
    memset(probe, 0, sizeof(*probe));
    if (!*ifo)
        return false;
    Ifo f = { *ifo, *ilen };
    bool ok = read_title(&f, ref->ttn, probe);
    rt_free(probe->cell);
    probe->cell = NULL;
    return ok;
}

int dvd_titles(const wchar_t *path, DvdTitleInfo *out, int cap)
{
    wchar_t dir[MAX_PATH];
    int only_vts;
    if (!resolve(path, dir, &only_vts))
        return 0;
    TitleRef refs[100];
    bool guessed;
    int nref = list_titles(dir, only_vts, refs, &guessed), n = 0;
    uint8_t *ifo = NULL;
    uint32_t ilen = 0;
    int ifo_vts = 0;
    DvdTitle *probe = rt_alloc(sizeof(*probe));
    for (int r = 0; r < nref && n < cap && probe; r++) {
        bool ok = probe_title(dir, &refs[r], &ifo, &ilen, &ifo_vts, probe);
        if (!ok && guessed && r > 0)
            break; // (past the set's last title)
        out[n].duration = ok ? probe->duration : -1;
        out[n].chapters = ok ? probe->nchapters : 0;
        n++;
    }
    rt_free(probe);
    rt_free(ifo);
    return n;
}

bool dvd_open(const wchar_t *path, int title, DvdTitle *t, char *err, size_t errcap)
{
    memset(t, 0, sizeof(*t));
    wchar_t dir[MAX_PATH];
    int only_vts;
    if (!resolve(path, dir, &only_vts)) {
        rt_strcpy(err, errcap, "not a DVD-Video folder");
        return false;
    }
    TitleRef refs[100];
    bool guessed;
    int nref = list_titles(dir, only_vts, refs, &guessed);
    if (!nref) {
        rt_strcpy(err, errcap, "DVD: no titles listed");
        return false;
    }
    // The one asked for, else the longest
    int best = -1;
    int64_t best_time = -1;
    uint8_t *ifo = NULL;
    uint32_t ilen = 0;
    int ifo_vts = 0;
    DvdTitle *probe = rt_alloc(sizeof(*probe));
    for (int r = 0; r < nref && probe; r++) {
        if (title > 0 && r + 1 != title && !guessed) // (guessed: all are looked at, to count them)
            continue;
        bool ok = probe_title(dir, &refs[r], &ifo, &ilen, &ifo_vts, probe);
        if (!ok && guessed && r > 0) {
            nref = r; // (past the set's last title)
            break;
        }
        if (ok && (title <= 0 || r + 1 == title) && probe->duration > best_time)
            best = r, best_time = probe->duration;
    }
    rt_free(probe);
    rt_free(ifo);
    if (best < 0) {
        rt_strcpy(err, errcap, title > 0 ? "DVD: no such title" : "DVD: no title we read");
        return false;
    }
    wchar_t base[16] = L"VTS_00_0";
    base[4] = (wchar_t)(L'0' + refs[best].vts / 10), base[5] = (wchar_t)(L'0' + refs[best].vts % 10);
    ifo = read_ifo(dir, base, "DVDVIDEO-VTS", &ilen);
    Ifo f = { ifo, ilen };
    if (!ifo || !read_title(&f, refs[best].ttn, t)) {
        rt_free(ifo);
        dvd_close(t);
        rt_strcpy(err, errcap, "DVD: the title's information can't be read");
        return false;
    }
    // the streams, as the title's first chain controls them
    uint32_t ptt = be32(ifo + 0xc8) * DVD_SECTOR;
    uint32_t first = ptt + be32(ifo + ptt + 8 + 4 * (uint32_t)(refs[best].ttn - 1));
    read_streams(&f, has(&f, first, 2) ? be16(ifo + first) : 1, t);
    rt_free(ifo);
    t->title = best + 1;
    t->titles = nref;
    t->vts = refs[best].vts;
    find_vobs(dir, t->vts, t);
    uint64_t total = 0;
    for (int i = 0; i < t->nvob; i++)
        total += t->vob_sectors[i];
    if (!t->nvob || t->cell[t->ncells - 1].last >= total) {
        dvd_close(t);
        rt_strcpy(err, errcap, "DVD: the title's VOB files are missing or short");
        return false;
    }
    return true;
}

// src into out (cap characters with the 0): false if it was cut short
static bool wcopy(wchar_t *out, size_t cap, const wchar_t *src)
{
    size_t n = wlen(src);
    bool whole = n < cap;
    n = whole ? n : cap - 1;
    memcpy(out, src, n * sizeof(wchar_t));
    out[n] = 0;
    return whole;
}

void dvd_name(const wchar_t *path, wchar_t *out, size_t cap)
{
    wchar_t dir[MAX_PATH];
    int vts;
    if (!cap)
        return;
    out[0] = 0;
    if (!resolve(path, dir, &vts))
        return;
    size_t n = wlen(dir);
    while (n > 0 && (dir[n - 1] == L'\\' || dir[n - 1] == L'/'))
        dir[--n] = 0;
    if (name_is(rt_path_filename(dir), L"VIDEO_TS")) { // the folder or disc holding it
        n -= 8;
        while (n > 0 && (dir[n - 1] == L'\\' || dir[n - 1] == L'/'))
            n--;
        dir[n] = 0;
    }
    if (n == 2 && dir[1] == L':') { // a drive: its volume label
        wchar_t root[4] = { dir[0], L':', L'\\', 0 }, label[MAX_PATH + 1];
        if (GetVolumeInformationW(root, label, MAX_PATH + 1, NULL, NULL, NULL, NULL, 0) && label[0])
            wcopy(out, cap, label);
        else if (wcopy(out, cap, L"DVD (?)")) // (no colon: the name goes in screenshots' file names)
            out[5] = dir[0];
        return;
    }
    wcopy(out, cap, n ? rt_path_filename(dir) : L"DVD");
}

void dvd_close(DvdTitle *t)
{
    rt_free(t->cell);
    t->cell = NULL;
    t->ncells = 0;
}
