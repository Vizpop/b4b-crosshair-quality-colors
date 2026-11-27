/*
 * B4B Crosshair Quality Color Editor
 * C / Win32, standalone exe, no runtime dependencies.
 *
 * Lets the user pick one color per item quality and writes them into
 *   %LOCALAPPDATA%\Back4Blood\Steam\Saved\SaveGames\PlayerSettingsGame.sav
 *   -> colorBlindCustomColorPalette.groupMap -> Quality0..Quality5
 *
 * Only those six keys are modified; every other setting is preserved byte
 * for byte. The file is backed up before writing.
 *
 * Build (MinGW):
 *   windres palette_editor.rc -O coff -o palette_editor_res.o
 *   gcc -Os -s -mwindows -municode -static -o palette_editor.exe \
 *       palette_editor.c palette_editor_res.o -lcomdlg32 -lm -lshell32
 *
 * Self-test:
 *   palette_editor.exe --selftest
 */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

/* 0 = default: convert picker sRGB to linear before writing
        (on-screen color matches the picker)
   1 = raw linear: write 8-bit/255 directly (matches older values) */
static int g_raw_linear = 0;

static double srgb_to_linear(double v)
{
    if (v <= 0.04045) return v / 12.92;
    return pow((v + 0.055) / 1.055, 2.4);
}

static double linear_to_srgb(double v)
{
    if (v <= 0.0031308) return v * 12.92;
    return 1.055 * pow(v, 1.0 / 2.4) - 0.055;
}

static double chan_to_display(int c8)
{
    double v = c8 / 255.0;
    return g_raw_linear ? v : srgb_to_linear(v);
}

static int display_to_chan(double v)
{
    double d = g_raw_linear ? v : linear_to_srgb(v);
    if (d < 0) d = 0;
    if (d > 1) d = 1;
    return (int)(d * 255.0 + 0.5);
}

#define APP_TITLE L"B4B Crosshair Quality Colors"
#define NQ 6

static const wchar_t* QUALITY_NAMES[NQ] = {
    L"Broken", L"Improvised", L"Uncommon",
    L"Standard", L"Superior", L"Perfect"
};
static const char* QUALITY_KEYS[NQ] = {
    "Quality0", "Quality1", "Quality2", "Quality3", "Quality4", "Quality5"
};

static COLORREF g_color[NQ];      /* currently selected colors (8-bit sRGB) */
/* Default palette: measured values from the 2026-11-19 quality mod (sRGB) */
static const COLORREF g_default[NQ] = {
    RGB(140, 38, 38),   /* Broken */
    RGB(241, 241, 240), /* Improvised */
    RGB(103, 232, 102), /* Uncommon */
    RGB(4, 148, 242),   /* Standard */
    RGB(242, 59, 242),  /* Superior */
    RGB(243, 183, 49),  /* Perfect */
};
static wchar_t g_status[512];
static HWND g_swatches[NQ];
static HWND g_hex[NQ];
static HWND g_status_label;
static HBRUSH g_bg_brush;
static HBRUSH g_brush[NQ];
static double g_scale = 1.0;
#define S(v) ((int)((v) * g_scale + 0.5))

static void update_color_ui(HWND hwnd)
{
    wchar_t buf[32];
    for (int i = 0; i < NQ; i++) {
        if (g_brush[i]) { DeleteObject(g_brush[i]); g_brush[i] = NULL; }
        g_brush[i] = CreateSolidBrush(g_color[i]);
        if (g_hex[i]) {
            _snwprintf(buf, 32, L"#%02X%02X%02X",
                       GetRValue(g_color[i]), GetGValue(g_color[i]), GetBValue(g_color[i]));
            buf[31] = 0;
            SetWindowTextW(g_hex[i], buf);
        }
    }
    InvalidateRect(hwnd, NULL, TRUE);
}

/* ---------------- files and paths ---------------- */

static void get_settings_path(wchar_t* out, size_t cch)
{
    wchar_t base[MAX_PATH] = {0};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        out[0] = 0;
        return;
    }
    _snwprintf(out, cch, L"%s\\Back4Blood\\Steam\\Saved\\SaveGames\\PlayerSettingsGame.sav", base);
    out[cch - 1] = 0;
}

static int read_whole_file(const wchar_t* path, char** out, size_t* out_len)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > (4 << 20)) {
        CloseHandle(h);
        return -2;
    }
    size_t n = (size_t)sz.QuadPart;
    char* buf = (char*)malloc(n + 1);
    if (!buf) { CloseHandle(h); return -3; }
    DWORD got = 0;
    if (!ReadFile(h, buf, (DWORD)n, &got, NULL) || got != n) {
        free(buf); CloseHandle(h); return -4;
    }
    buf[n] = 0;
    CloseHandle(h);
    *out = buf;
    *out_len = n;
    return 0;
}

static int write_whole_file(const wchar_t* path, const char* data, size_t len)
{
    wchar_t tmp[MAX_PATH + 8];
    _snwprintf(tmp, MAX_PATH + 8, L"%s.tmp", path);
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    DWORD wrote = 0;
    BOOL ok = WriteFile(h, data, (DWORD)len, &wrote, NULL) && wrote == len;
    CloseHandle(h);
    if (!ok) { DeleteFileW(tmp); return -2; }
    if (!MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(tmp); return -3; }
    return 0;
}

static void make_backup(const wchar_t* path, wchar_t* out, size_t cch)
{
    if (!out || cch == 0) return;
    out[0] = 0;
    wchar_t orig[MAX_PATH + 64], bak[MAX_PATH + 64];
    _snwprintf(orig, MAX_PATH + 64, L"%s.original", path);
    orig[MAX_PATH + 63] = 0;
    _snwprintf(bak, MAX_PATH + 64, L"%s.bak", path);
    bak[MAX_PATH + 63] = 0;
    if (GetFileAttributesW(orig) == INVALID_FILE_ATTRIBUTES) {
        /* first modification: keep the original as .original (never overwritten) */
        CopyFileW(path, orig, TRUE);
        lstrcpynW(out, orig, (int)cch);
    } else {
        /* afterwards: store the previous state as .bak (overwritten each time) */
        CopyFileW(path, bak, FALSE);
        lstrcpynW(out, bak, (int)cch);
    }
}

static int is_game_running(void)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    int found = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"Back4Blood.exe") == 0) { found = 1; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

/* ---------------- groupMap parsing / rewriting ---------------- */

static char* skip_ws(char* p, char* end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

/* Locate the object range of "groupMap" in buf: [*obj_start, *obj_end) including braces */
static char* find_sub(const char* hay, size_t n, const char* needle, size_t m)
{
    if (m == 0 || n < m) return NULL;
    for (size_t i = 0; i + m <= n; i++) {
        if (hay[i] == needle[0] && memcmp(hay + i, needle, m) == 0)
            return (char*)(hay + i);
    }
    return NULL;
}

static int find_group_map(char* buf, size_t len, char** obj_start, char** obj_end)
{
    char* end = buf + len;
    char* key = find_sub(buf, len, "\"groupMap\"", 10);
    if (!key) return 0;
    char* p = skip_ws(key + 10, end);
    if (p >= end || *p != ':') return 0;
    p = skip_ws(p + 1, end);
    if (p >= end || *p != '{') return 0;
    int depth = 0;
    char* q = p;
    while (q < end) {
        if (*q == '"') {          /* skip strings */
            q++;
            while (q < end && *q != '"') { if (*q == '\\' && q + 1 < end) q++; q++; }
        } else if (*q == '{') {
            depth++;
        } else if (*q == '}') {
            depth--;
            if (depth == 0) { *obj_start = p; *obj_end = q + 1; return 1; }
        }
        q++;
    }
    return 0;
}

/* Parse entries of groupMap: key -> (value_start, value_end); every value is a {...} object */
typedef struct { char* key; char* vstart; char* vend; } Entry;

static int parse_entries(char* s, char* e, Entry* ents, int max, int* count)
{
    int n = 0;
    char* p = skip_ws(s + 1, e - 1);
    if (p < e - 1 && *p == '}') { *count = 0; return 0; }
    while (p < e - 1) {
        if (*p != '"') return -1;
        char* kstart = ++p;
        while (p < e - 1 && *p != '"') p++;
        if (p >= e - 1) return -1;
        *p = 0;                    /* terminate the key */
        char* key = kstart;
        p = skip_ws(p + 1, e - 1);
        if (p >= e - 1 || *p != ':') return -1;
        p = skip_ws(p + 1, e - 1);
        if (p >= e - 1 || *p != '{') return -1;
        char* vstart = p;
        int depth = 0;
        while (p < e - 1) {
            if (*p == '"') {
                p++;
                while (p < e - 1 && *p != '"') { if (*p == '\\' && p + 1 < e - 1) p++; p++; }
            } else if (*p == '{') depth++;
            else if (*p == '}') { depth--; if (depth == 0) { p++; break; } }
            p++;
        }
        char* vend = p;
        if (n >= max) return -1;
        ents[n].key = key; ents[n].vstart = vstart; ents[n].vend = vend;
        n++;
        p = skip_ws(p, e - 1);
        if (p < e - 1 && *p == ',') { p++; p = skip_ws(p, e - 1); }
    }
    *count = n;
    return 0;
}

/* Build a new groupMap block; colors are 8-bit RGB (0..255) */
static char* rebuild_group_map(char* block_start, char* block_end,
                               const COLORREF colors[NQ], size_t* out_len)
{
    /* Copy the block so parse_entries can terminate keys in place */
    size_t blen = (size_t)(block_end - block_start);
    char* copy = (char*)malloc(blen + 1);
    if (!copy) return NULL;
    memcpy(copy, block_start, blen);
    copy[blen] = 0;

    Entry ents[128];
    int n = 0;
    if (parse_entries(copy, copy + blen, ents, 128, &n) != 0) { free(copy); return NULL; }

    size_t cap = blen + NQ * 96 + 16;
    char* out = (char*)malloc(cap);
    if (!out) { free(copy); return NULL; }
    char* w = out;
    *w++ = '{';
    int first = 1;

    /* 1) keep non-Quality entries in their original order */
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 0) {
            for (int i = 0; i < n; i++) {
                int is_q = 0;
                for (int k = 0; k < NQ; k++) if (strcmp(ents[i].key, QUALITY_KEYS[k]) == 0) { is_q = 1; break; }
                if (is_q) continue;
                size_t need = strlen(ents[i].key) + (size_t)(ents[i].vend - ents[i].vstart) + 8;
                if ((size_t)(w - out) + need > cap) { free(out); free(copy); return NULL; }
                if (!first) *w++ = ',';
                first = 0;
                *w++ = '"';
                memcpy(w, ents[i].key, strlen(ents[i].key));
                w += strlen(ents[i].key);
                *w++ = '"'; *w++ = ':';
                memcpy(w, ents[i].vstart, (size_t)(ents[i].vend - ents[i].vstart));
                w += (ents[i].vend - ents[i].vstart);
            }
        }
    }
    /* 2) append all Quality keys with the new values */
    for (int k = 0; k < NQ; k++) {
        int c = colors[k];
        double r = chan_to_display(c & 0xFF);
        double gg = chan_to_display((c >> 8) & 0xFF);
        double b = chan_to_display((c >> 16) & 0xFF);
        if ((size_t)(w - out) + 128 > cap) { free(out); free(copy); return NULL; }
        if (!first) *w++ = ',';
        first = 0;
        w += sprintf(w, "\"%s\":{\"r\":%.6f,\"g\":%.6f,\"b\":%.6f,\"a\":1.000000}",
                     QUALITY_KEYS[k], r, gg, b);
    }
    *w++ = '}';
    *w = 0;
    free(copy);
    *out_len = (size_t)(w - out);
    return out;
}

/* Apply colors: read file -> rebuild groupMap -> backup -> atomic write.
   Returns 0 = written, 2 = no change (nothing written), negative = error code. */
static int apply_colors(const wchar_t* path, const COLORREF colors[NQ], wchar_t* bak_out, size_t bak_cch)
{
    if (bak_out && bak_cch) bak_out[0] = 0;
    char* buf = NULL;
    size_t len = 0;
    int rc = read_whole_file(path, &buf, &len);
    if (rc != 0) return rc;
    char* obj_s = NULL, *obj_e = NULL;
    if (!find_group_map(buf, len, &obj_s, &obj_e)) { free(buf); return -10; }
    size_t blen = 0;
    char* block = rebuild_group_map(obj_s, obj_e, colors, &blen);
    if (!block) { free(buf); return -11; }
    size_t head = (size_t)(obj_s - buf);
    size_t tail = (size_t)((buf + len) - obj_e);
    size_t nlen = head + blen + tail;
    char* nbuf = (char*)malloc(nlen + 1);
    if (!nbuf) { free(buf); free(block); return -12; }
    memcpy(nbuf, buf, head);
    memcpy(nbuf + head, block, blen);
    memcpy(nbuf + head + blen, obj_e, tail);
    nbuf[nlen] = 0;
    if (nlen == len && memcmp(nbuf, buf, len) == 0) {
        free(buf); free(block); free(nbuf);
        return 2;
    }
    make_backup(path, bak_out, bak_cch);
    rc = write_whole_file(path, nbuf, nlen);
    free(buf); free(block); free(nbuf);
    return rc;
}

/* Read current colors into colors[]; missing keys keep their incoming value */
static int load_colors(const wchar_t* path, COLORREF colors[NQ])
{
    char* buf = NULL;
    size_t len = 0;
    if (read_whole_file(path, &buf, &len) != 0) return -1;
    char* obj_s = NULL, *obj_e = NULL;
    if (!find_group_map(buf, len, &obj_s, &obj_e)) { free(buf); return -2; }
    size_t blen = (size_t)(obj_e - obj_s);
    char* copy = (char*)malloc(blen + 1);
    if (!copy) { free(buf); return -3; }
    memcpy(copy, obj_s, blen);
    copy[blen] = 0;
    Entry ents[128];
    int n = 0;
    if (parse_entries(copy, copy + blen, ents, 128, &n) != 0) { free(copy); free(buf); return -4; }
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < NQ; k++) {
            if (strcmp(ents[i].key, QUALITY_KEYS[k]) == 0) {
                float r = 0, g = 0, b = 0;
                char* vs = ents[i].vstart;
                char* ve = ents[i].vend;
                char* rr = find_sub(vs, (size_t)(ve - vs), "\"r\"", 3);
                char* gg = find_sub(vs, (size_t)(ve - vs), "\"g\"", 3);
                char* bb = find_sub(vs, (size_t)(ve - vs), "\"b\"", 3);
                if (rr) { char* c = strchr(rr, ':'); if (c) r = (float)atof(c + 1); }
                if (gg) { char* c = strchr(gg, ':'); if (c) g = (float)atof(c + 1); }
                if (bb) { char* c = strchr(bb, ':'); if (c) b = (float)atof(c + 1); }
                int R = display_to_chan(r), G = display_to_chan(g), B = display_to_chan(b);
                colors[k] = RGB(R, G, B);
            }
        }
    }
    free(copy); free(buf);
    return 0;
}

/* Remove the Quality keys (restore the original groupMap).
   Returns 0 = written, 2 = keys were not present, negative = error code. */
static int remove_quality_keys(const wchar_t* path, wchar_t* bak_out, size_t bak_cch)
{
    if (bak_out && bak_cch) bak_out[0] = 0;
    char* buf = NULL;
    size_t len = 0;
    if (read_whole_file(path, &buf, &len) != 0) return -1;
    char* obj_s = NULL, *obj_e = NULL;
    if (!find_group_map(buf, len, &obj_s, &obj_e)) { free(buf); return -2; }
    size_t blen = (size_t)(obj_e - obj_s);
    char* copy = (char*)malloc(blen + 1);
    if (!copy) { free(buf); return -3; }
    memcpy(copy, obj_s, blen);
    copy[blen] = 0;
    Entry ents[128];
    int n = 0;
    if (parse_entries(copy, copy + blen, ents, 128, &n) != 0) { free(copy); free(buf); return -4; }
    size_t cap = blen + 16;
    char* out = (char*)malloc(cap);
    if (!out) { free(copy); free(buf); return -5; }
    char* w = out;
    int first = 1;
    *w++ = '{';
    for (int i = 0; i < n; i++) {
        int is_q = 0;
        for (int k = 0; k < NQ; k++) if (strcmp(ents[i].key, QUALITY_KEYS[k]) == 0) { is_q = 1; break; }
        if (is_q) continue;
        if (!first) *w++ = ',';
        first = 0;
        *w++ = '"'; memcpy(w, ents[i].key, strlen(ents[i].key)); w += strlen(ents[i].key); *w++ = '"'; *w++ = ':';
        memcpy(w, ents[i].vstart, (size_t)(ents[i].vend - ents[i].vstart)); w += (ents[i].vend - ents[i].vstart);
    }
    *w++ = '}';
    *w = 0;
    size_t head = (size_t)(obj_s - buf), tail = (size_t)((buf + len) - obj_e);
    size_t nlen = head + (size_t)(w - out) + tail;
    char* nbuf = (char*)malloc(nlen + 1);
    if (!nbuf) { free(buf); free(copy); free(out); return -6; }
    memcpy(nbuf, buf, head);
    memcpy(nbuf + head, out, (size_t)(w - out));
    memcpy(nbuf + head + (size_t)(w - out), obj_e, tail);
    nbuf[nlen] = 0;
    if (nlen == len && memcmp(nbuf, buf, len) == 0) {
        free(buf); free(copy); free(out); free(nbuf);
        return 2;
    }
    make_backup(path, bak_out, bak_cch);
    int rc = write_whole_file(path, nbuf, nlen);
    free(buf); free(copy); free(out); free(nbuf);
    return rc;
}

/* ---------------- GUI ---------------- */
#include "lang_strings.h"

static HWND create_main_window(HINSTANCE inst);
static void refresh_language(HWND hwnd);
static void layout_controls(HWND hwnd);

#define ID_BTN_APPLY   101
#define ID_BTN_RELOAD  102
#define ID_BTN_REMOVE  103
#define ID_CHK_RAW     104
#define ID_LANG_COMBO  105
#define ID_BTN_DEFAULT 106
#define ID_BTN_OPENFOLDER 107
#define ID_SWATCH_BASE 200
#define WM_APP_REBUILD (WM_APP + 1)

static int g_lang = 2;              /* default English (ORDER: arAE,de,en,...) */
static int g_rebuild = 0;
static HWND g_h_tip, g_h_lang, g_h_combo, g_h_status;
static HWND g_h_qname[NQ], g_h_pick[NQ];
static HWND g_h_apply, g_h_reload, g_h_remove, g_h_chk, g_h_default, g_h_openfolder;
static HFONT g_font = NULL;
static wchar_t g_ini_path[MAX_PATH];
static const wchar_t** g_cur = NULL;   /* table-driven: points at the current language row */

static const wchar_t* T(int id) { return g_cur ? g_cur[id] : L""; }

static const wchar_t* font_name_for(int lang)
{
    const wchar_t* code = g_lang_codes[lang];
    if (wcscmp(code, L"ja") == 0) return L"Yu Gothic UI";
    if (wcscmp(code, L"ko") == 0) return L"Malgun Gothic";
    if (wcscmp(code, L"zhHans") == 0 || wcscmp(code, L"zhHant") == 0) return L"Microsoft YaHei UI";
    return L"Segoe UI";
}

static void get_ini_path(void)
{
    DWORD n = GetModuleFileNameW(NULL, g_ini_path, MAX_PATH);
    if (n == 0) { g_ini_path[0] = 0; return; }
    wchar_t* p = wcsrchr(g_ini_path, L'\\');
    if (p) { p[1] = 0; } else { g_ini_path[0] = 0; return; }
    wcscat(g_ini_path, L"palette_editor.ini");
}

static void load_lang(void)
{
    wchar_t buf[32] = {0};
    GetPrivateProfileStringW(L"ui", L"lang", L"en", buf, 32, g_ini_path);
    g_lang = 2;
    for (int i = 0; i < LANG_COUNT; i++) {
        if (wcscmp(buf, g_lang_codes[i]) == 0) { g_lang = i; break; }
    }
    g_cur = (const wchar_t**)g_str[g_lang];
}

static void save_lang(void)
{
    if (g_ini_path[0]) WritePrivateProfileStringW(L"ui", L"lang", g_lang_codes[g_lang], g_ini_path);
}

static HWND g_main;

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    static wchar_t settings[MAX_PATH + 64];
    static HFONT font = NULL;

    switch (msg) {
    case WM_CREATE: {
        HDC sdc = GetDC(hwnd);
        g_scale = GetDeviceCaps(sdc, LOGPIXELSX) / 96.0;
        ReleaseDC(hwnd, sdc);
        if (g_font) DeleteObject(g_font);
        g_font = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH, font_name_for(g_lang));
        font = g_font;
        if (!g_bg_brush) g_bg_brush = CreateSolidBrush(RGB(243, 243, 243));
        get_settings_path(settings, MAX_PATH + 64);

        HWND tip = CreateWindowExW(0, L"STATIC", T(S_TIP), WS_CHILD | WS_VISIBLE,
                                   S(16), S(12), S(540), S(20), hwnd, NULL, NULL, NULL);
        g_h_tip = tip;
        SendMessageW(tip, WM_SETFONT, (WPARAM)font, TRUE);

        HWND llab = CreateWindowExW(0, L"STATIC", T(S_LANG), WS_CHILD | WS_VISIBLE,
                                    S(520), S(12), S(54), S(20), hwnd, NULL, NULL, NULL);
        g_h_lang = llab;
        SendMessageW(llab, WM_SETFONT, (WPARAM)font, TRUE);
        HWND combo = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL |
                                     CBS_DROPDOWNLIST, S(576), S(8), S(140), S(220),
                                     hwnd, (HMENU)ID_LANG_COMBO, NULL, NULL);
        g_h_combo = combo;
        SendMessageW(combo, WM_SETFONT, (WPARAM)font, TRUE);
        for (int i = 0; i < LANG_COUNT; i++)
            SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)g_lang_names[i]);
        SendMessageW(combo, CB_SETCURSEL, g_lang, 0);

        int y = S(44);
        for (int i = 0; i < NQ; i++) {
            HWND lab = CreateWindowExW(0, L"STATIC", T(S_Q0 + i), WS_CHILD | WS_VISIBLE,
                                       S(16), y + S(4), S(170), S(22), hwnd, NULL, NULL, NULL);
            g_h_qname[i] = lab;
            SendMessageW(lab, WM_SETFONT, (WPARAM)font, TRUE);

            HWND sw = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOTIFY,
                                      S(196), y, S(78), S(26), hwnd,
                                      (HMENU)(INT_PTR)(ID_SWATCH_BASE + i), NULL, NULL);
            g_swatches[i] = sw;

            HWND swbtn = CreateWindowExW(0, L"BUTTON", T(S_PICK), WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                         S(284), y, S(84), S(26), hwnd,
                                         (HMENU)(INT_PTR)(ID_SWATCH_BASE + i), NULL, NULL);
            g_h_pick[i] = swbtn;
            SendMessageW(swbtn, WM_SETFONT, (WPARAM)font, TRUE);

            g_hex[i] = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                                       S(380), y + S(4), S(100), S(20), hwnd, NULL, NULL, NULL);
            SendMessageW(g_hex[i], WM_SETFONT, (WPARAM)font, TRUE);
            y += S(34);
        }

        int by = y + S(8);
        HWND b1 = CreateWindowExW(0, L"BUTTON", T(S_APPLY), WS_CHILD | WS_VISIBLE,
                                  S(16), by, S(150), S(30), hwnd, (HMENU)ID_BTN_APPLY, NULL, NULL);
        HWND b2 = CreateWindowExW(0, L"BUTTON", T(S_RELOAD), WS_CHILD | WS_VISIBLE,
                                  S(176), by, S(96), S(30), hwnd, (HMENU)ID_BTN_RELOAD, NULL, NULL);
        HWND b3 = CreateWindowExW(0, L"BUTTON", T(S_REMOVE), WS_CHILD | WS_VISIBLE,
                                  S(282), by, S(140), S(30), hwnd, (HMENU)ID_BTN_REMOVE, NULL, NULL);
        HWND b4 = CreateWindowExW(0, L"BUTTON", T(S_DEFCOLOR), WS_CHILD | WS_VISIBLE,
                                  S(428), by, S(140), S(30), hwnd, (HMENU)ID_BTN_DEFAULT, NULL, NULL);
        HWND chk = CreateWindowExW(0, L"BUTTON", T(S_RAW),
                                   WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                   S(16), by + S(38), S(300), S(22), hwnd, (HMENU)ID_CHK_RAW, NULL, NULL);
        g_h_apply = b1; g_h_reload = b2; g_h_remove = b3; g_h_chk = chk; g_h_default = b4;
        HWND b5 = CreateWindowExW(0, L"BUTTON", T(S_OPENFOLDER), WS_CHILD | WS_VISIBLE,
                                  S(330), by + S(38), S(160), S(26), hwnd,
                                  (HMENU)ID_BTN_OPENFOLDER, NULL, NULL);
        g_h_openfolder = b5;
        SendMessageW(b1, WM_SETFONT, (WPARAM)font, TRUE);
        SendMessageW(b2, WM_SETFONT, (WPARAM)font, TRUE);
        SendMessageW(b3, WM_SETFONT, (WPARAM)font, TRUE);
        SendMessageW(b4, WM_SETFONT, (WPARAM)font, TRUE);
        SendMessageW(chk, WM_SETFONT, (WPARAM)font, TRUE);
        SendMessageW(b5, WM_SETFONT, (WPARAM)font, TRUE);
        CheckDlgButton(hwnd, ID_CHK_RAW, g_raw_linear ? BST_CHECKED : BST_UNCHECKED);

        g_status_label = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                                         S(16), by + S(44), S(680), S(44), hwnd, NULL, NULL, NULL);
        SendMessageW(g_status_label, WM_SETFONT, (WPARAM)font, TRUE);
        g_h_status = g_status_label;

        memcpy(g_color, g_default, sizeof(g_color));

        COLORREF cur[NQ];
        memcpy(cur, g_color, sizeof(cur));
        if (load_colors(settings, cur) == 0) {
            memcpy(g_color, cur, sizeof(g_color));
            lstrcpyW(g_status, T(S_LOADED));
        } else {
            lstrcpyW(g_status, T(S_LOADFAIL));
        }
        update_color_ui(hwnd);
        SetWindowTextW(g_status_label, g_status);
        layout_controls(hwnd);
        return 0;
    }

    case WM_SIZE:
        layout_controls(hwnd);
        return 0;

    case WM_GETMINMAXINFO: {
        MINMAXINFO* mmi = (MINMAXINFO*)lp;
        mmi->ptMinTrackSize.x = S(560);
        mmi->ptMinTrackSize.y = S(340);
        return 0;
    }

    case WM_CLOSE: {
        WINDOWPLACEMENT wp;
        wp.length = sizeof(wp);
        if (GetWindowPlacement(hwnd, &wp)) {
            RECT r = wp.rcNormalPosition;
            wchar_t buf[64];
            _snwprintf(buf, 64, L"%d,%d,%d,%d", (int)r.left, (int)r.top,
                       (int)(r.right - r.left), (int)(r.bottom - r.top));
            buf[63] = 0;
            WritePrivateProfileStringW(L"window", L"rect", buf, g_ini_path);
            WritePrivateProfileStringW(L"window", L"max",
                                       wp.showCmd == SW_SHOWMAXIMIZED ? L"1" : L"0", g_ini_path);
        }
        DestroyWindow(hwnd);
        return 0;
    }

    case WM_CTLCOLORSTATIC: {
        for (int i = 0; i < NQ; i++) {
            if ((HWND)lp == g_swatches[i]) return (LRESULT)GetStockObject(NULL_BRUSH);
        }
        SetBkMode((HDC)wp, TRANSPARENT);
        SetTextColor((HDC)wp, RGB(32, 32, 32));
        return (LRESULT)(g_bg_brush ? g_bg_brush : GetSysColorBrush(COLOR_BTNFACE));
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        for (int i = 0; i < NQ; i++) {
            RECT r;
            GetWindowRect(g_swatches[i], &r);
            MapWindowPoints(HWND_DESKTOP, hwnd, (POINT*)&r, 2);
            HBRUSH bg = g_bg_brush ? g_bg_brush : GetSysColorBrush(COLOR_BTNFACE);
            FillRect(dc, &r, bg);
            HPEN pen = CreatePen(PS_SOLID, 1, RGB(200, 200, 200));
            HBRUSH br = CreateSolidBrush(g_color[i]);
            HGDIOBJ op = SelectObject(dc, pen);
            HGDIOBJ ob = SelectObject(dc, br);
            RoundRect(dc, r.left, r.top, r.right, r.bottom, S(8), S(8));
            SelectObject(dc, op);
            SelectObject(dc, ob);
            DeleteObject(pen);
            DeleteObject(br);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == ID_LANG_COMBO && HIWORD(wp) == CBN_SELCHANGE) {
            int idx = (int)SendMessageW((HWND)lp, CB_GETCURSEL, 0, 0);
            if (idx >= 0 && idx < LANG_COUNT && idx != g_lang) {
                g_lang = idx;
                g_cur = (const wchar_t**)g_str[g_lang];
                save_lang();
                refresh_language(hwnd);
            }
            return 0;
        }
        if (id == ID_CHK_RAW) {
            g_raw_linear = (IsDlgButtonChecked(hwnd, ID_CHK_RAW) == BST_CHECKED);
            SetWindowTextW(g_status_label, g_raw_linear ? T(S_RAWON) : T(S_SRGB));
            return 0;
        }
        if (id >= ID_SWATCH_BASE && id < ID_SWATCH_BASE + NQ) {
            int idx = id - ID_SWATCH_BASE;
            COLORREF custom[16];
            memset(custom, 0, sizeof(custom));
            custom[0] = g_color[idx];
            CHOOSECOLORW cc;
            memset(&cc, 0, sizeof(cc));
            cc.lStructSize = sizeof(cc);
            cc.hwndOwner = hwnd;
            cc.rgbResult = g_color[idx];
            cc.lpCustColors = custom;
            cc.Flags = CC_FULLOPEN | CC_RGBINIT;
            if (ChooseColorW(&cc)) {
                g_color[idx] = cc.rgbResult;
                update_color_ui(hwnd);
                SetWindowTextW(g_status_label, T(S_PICKED));
            }
            return 0;
        }
        if (id == ID_BTN_APPLY) {
            COLORREF colors[NQ];
            memcpy(colors, g_color, sizeof(colors));
            if (is_game_running()) {
                if (MessageBoxW(hwnd, T(S_GAMERUN), T(S_TITLE),
                                MB_ICONWARNING | MB_YESNO) != IDYES) return 0;
            }
            wchar_t bak[MAX_PATH + 64] = {0};
            int rc = apply_colors(settings, colors, bak, MAX_PATH + 64);
            wchar_t line[512];
            if (rc == 0) {
                const wchar_t* name = wcsrchr(bak, L'\\') ? wcsrchr(bak, L'\\') + 1 : bak;
                _snwprintf(line, 512, T(S_APPLIED), name);
                line[511] = 0;
                wchar_t full[768];
                _snwprintf(full, 768, L"%ls\r\n%ls", line, T(S_APPLIED2));
                full[767] = 0;
                SetWindowTextW(g_status_label, full);
            } else if (rc == 2) {
                SetWindowTextW(g_status_label, T(S_NOCHANGE));
            } else {
                _snwprintf(line, 512, T(S_APPLYFAIL), rc);
                line[511] = 0;
                SetWindowTextW(g_status_label, line);
            }
            return 0;
        }
        if (id == ID_BTN_RELOAD) {
            COLORREF cur[NQ];
            memcpy(cur, g_color, sizeof(cur));
            if (load_colors(settings, cur) == 0) {
                for (int i = 0; i < NQ; i++) g_color[i] = cur[i];
                update_color_ui(hwnd);
                SetWindowTextW(g_status_label, T(S_LOADED));
            } else {
                SetWindowTextW(g_status_label, T(S_LOADFAIL));
            }
            return 0;
        }
        if (id == ID_BTN_DEFAULT) {
            memcpy(g_color, g_default, sizeof(g_color));
            update_color_ui(hwnd);
            SetWindowTextW(g_status_label, T(S_DEFSET));
            return 0;
        }
        if (id == ID_BTN_OPENFOLDER) {
            wchar_t dir[MAX_PATH + 64];
            lstrcpynW(dir, settings, MAX_PATH + 64);
            wchar_t* p = wcsrchr(dir, L'\\');
            if (p) *p = 0;
            ShellExecuteW(NULL, L"open", dir, NULL, NULL, SW_SHOWNORMAL);
            return 0;
        }
        if (id == ID_BTN_REMOVE) {
            if (MessageBoxW(hwnd, T(S_REMCONF), T(S_TITLE),
                            MB_ICONQUESTION | MB_YESNO) != IDYES) return 0;
            wchar_t bak[MAX_PATH + 64] = {0};
            int rc = remove_quality_keys(settings, bak, MAX_PATH + 64);
            wchar_t line[512];
            if (rc == 0) {
                const wchar_t* name = wcsrchr(bak, L'\\') ? wcsrchr(bak, L'\\') + 1 : bak;
                _snwprintf(line, 512, T(S_REMOVED), name);
                line[511] = 0;
                SetWindowTextW(g_status_label, line);
            } else if (rc == 2) {
                SetWindowTextW(g_status_label, T(S_NOCHANGE));
            } else {
                _snwprintf(line, 512, T(S_APPLYFAIL), rc);
                line[511] = 0;
                SetWindowTextW(g_status_label, line);
            }
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        return 0;
    }

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void refresh_language(HWND hwnd)
{
    if (g_font) DeleteObject(g_font);
    g_font = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                         OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                         DEFAULT_PITCH, font_name_for(g_lang));
    HWND basics[] = { hwnd, g_h_tip, g_h_lang, g_h_combo, g_h_status,
                      g_h_apply, g_h_reload, g_h_remove, g_h_chk, g_h_default, g_h_openfolder };
    for (int i = 0; i < (int)(sizeof(basics) / sizeof(basics[0])); i++)
        if (basics[i]) SendMessageW(basics[i], WM_SETFONT, (WPARAM)g_font, TRUE);
    for (int i = 0; i < NQ; i++) {
        if (g_h_qname[i]) { SetWindowTextW(g_h_qname[i], T(S_Q0 + i)); SendMessageW(g_h_qname[i], WM_SETFONT, (WPARAM)g_font, TRUE); }
        if (g_h_pick[i]) { SetWindowTextW(g_h_pick[i], T(S_PICK)); SendMessageW(g_h_pick[i], WM_SETFONT, (WPARAM)g_font, TRUE); }
    }
    SetWindowTextW(hwnd, T(S_TITLE));
    if (g_h_tip) SetWindowTextW(g_h_tip, T(S_TIP));
    if (g_h_lang) SetWindowTextW(g_h_lang, T(S_LANG));
    if (g_h_apply) SetWindowTextW(g_h_apply, T(S_APPLY));
    if (g_h_reload) SetWindowTextW(g_h_reload, T(S_RELOAD));
    if (g_h_remove) SetWindowTextW(g_h_remove, T(S_REMOVE));
    if (g_h_default) SetWindowTextW(g_h_default, T(S_DEFCOLOR));
    if (g_h_openfolder) SetWindowTextW(g_h_openfolder, T(S_OPENFOLDER));
    if (g_h_chk) SetWindowTextW(g_h_chk, T(S_RAW));
    if (g_h_status) SetWindowTextW(g_h_status, g_raw_linear ? T(S_RAWON) : T(S_SRGB));
    InvalidateRect(hwnd, NULL, TRUE);
}

static void layout_controls(HWND hwnd)
{
    if (!g_h_apply || !g_h_tip) return;
    RECT rc;
    GetClientRect(hwnd, &rc);
    int cx = rc.right, cy = rc.bottom;
    if (cx < S(400) || cy < S(240)) return;
    int pad = S(16);
    int lang_w = S(140), lab_w = S(54);
    int tipw = cx - pad * 2 - lang_w - lab_w - S(8);
    if (tipw < S(160)) tipw = S(160);
    MoveWindow(g_h_tip, pad, S(12), tipw, S(20), TRUE);
    MoveWindow(g_h_lang, cx - pad - lang_w - lab_w - S(4), S(12), lab_w, S(20), TRUE);
    MoveWindow(g_h_combo, cx - pad - lang_w, S(8), lang_w, S(220), TRUE);

    int y = S(44);
    for (int i = 0; i < NQ; i++) {
        MoveWindow(g_h_qname[i], pad, y + S(4), S(170), S(22), TRUE);
        MoveWindow(g_swatches[i], S(196), y, S(78), S(26), TRUE);
        MoveWindow(g_h_pick[i], S(284), y, S(84), S(26), TRUE);
        MoveWindow(g_hex[i], S(380), y + S(4), S(100), S(20), TRUE);
        y += S(34);
    }
    int by = cy - S(112);
    if (by < y + S(8)) by = y + S(8);
    MoveWindow(g_h_apply, pad, by, S(150), S(30), TRUE);
    MoveWindow(g_h_reload, S(176), by, S(96), S(30), TRUE);
    MoveWindow(g_h_remove, S(282), by, S(140), S(30), TRUE);
    MoveWindow(g_h_default, S(428), by, S(140), S(30), TRUE);
    MoveWindow(g_h_chk, pad, by + S(38), S(300), S(22), TRUE);
    MoveWindow(g_h_openfolder, S(330), by + S(38), S(160), S(26), TRUE);
    MoveWindow(g_h_status, pad, by + S(70), cx - pad * 2, S(40), TRUE);
}

static HWND create_main_window(HINSTANCE inst)
{
    HDC screen = GetDC(NULL);
    if (screen) { g_scale = GetDeviceCaps(screen, LOGPIXELSX) / 96.0; ReleaseDC(NULL, screen); }

    wchar_t buf[64] = {0};
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    int w = S(760), h = S(430);
    GetPrivateProfileStringW(L"window", L"rect", L"", buf, 64, g_ini_path);
    int rx, ry, rw, rh;
    if (buf[0] && swscanf(buf, L"%d,%d,%d,%d", &rx, &ry, &rw, &rh) == 4
        && rw >= S(560) && rh >= S(340) && rw < 20000 && rh < 20000
        && rx > -20000 && ry > -20000 && rx < 20000 && ry < 20000) {
        x = rx; y = ry; w = rw; h = rh;
    } else {
        RECT wa;
        if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
            x = wa.left + ((wa.right - wa.left) - w) / 2;
            y = wa.top + ((wa.bottom - wa.top) - h) / 2;
        }
    }
    HWND hwnd = CreateWindowExW(0, L"B4BPaletteEditor", T(S_TITLE),
                                WS_OVERLAPPEDWINDOW,
                                x, y, w, h, NULL, NULL, inst, NULL);
    return hwnd;
}


/* ---------------- self-test ---------------- */

static int selftest(void)
{
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    wchar_t dir[MAX_PATH * 2], src[MAX_PATH * 2], dst[MAX_PATH * 2];
    _snwprintf(dir, MAX_PATH * 2, L"%sb4b_palette_c_selftest", tmp);
    CreateDirectoryW(dir, NULL);
    _snwprintf(dst, MAX_PATH * 2, L"%s\\PlayerSettingsGame.sav", dir);
    _snwprintf(src, MAX_PATH * 2, L"%s", dir);

    wchar_t real[MAX_PATH + 64];
    get_settings_path(real, MAX_PATH + 64);
    CopyFileW(real, dst, FALSE);

    COLORREF want[NQ] = { RGB(10,20,30), RGB(40,50,60), RGB(70,80,90), RGB(100,110,120), RGB(130,140,150), RGB(160,170,180) };
    wchar_t bakw[MAX_PATH + 64] = {0};
    int rc1 = apply_colors(dst, want, bakw, MAX_PATH + 64);
    int rc1b = apply_colors(dst, want, bakw, MAX_PATH + 64);   /* second call must return 2 */
    COLORREF got[NQ];
    memset(got, 0, sizeof(got));
    int rc2 = load_colors(dst, got);
    int ok = (rc1 == 0 && rc2 == 0);
    for (int i = 0; i < NQ && ok; i++) {
        if (abs(GetRValue(got[i]) - GetRValue(want[i])) > 1) ok = 0;
        if (abs(GetGValue(got[i]) - GetGValue(want[i])) > 1) ok = 0;
        if (abs(GetBValue(got[i]) - GetBValue(want[i])) > 1) ok = 0;
    }
    wchar_t log[MAX_PATH * 3];
    _snwprintf(log, MAX_PATH * 3, L"%s\\selftest.log", dir);
    FILE* f = _wfopen(log, L"w, ccs=UTF-8");
    if (f) {
        fwprintf(f, L"src=%ls\r\ndst=%ls\r\napply rc=%d (second=%d, expect 2)\r\nbak=%ls\r\nload rc=%d\r\n",
                 real, dst, rc1, rc1b, bakw, rc2);
        for (int i = 0; i < NQ; i++) {
            fwprintf(f, L"%d: want=%02x%02x%02x got=%02x%02x%02x\r\n", i,
                     GetRValue(want[i]), GetGValue(want[i]), GetBValue(want[i]),
                     GetRValue(got[i]), GetGValue(got[i]), GetBValue(got[i]));
        }
        fwprintf(f, L"RESULT=%ls\r\n", ok ? L"PASS" : L"FAIL");
        fclose(f);
    }
    return ok ? 0 : 1;
}

/* ---------------- entry point ---------------- */

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmd, int show)
{
    (void)prev;
    if (cmd && wcsstr(cmd, L"--selftest")) {
        return selftest();
    }
    get_ini_path();
    load_lang();
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1));
    wc.hIconSm = (HICON)LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1),
                                   IMAGE_ICON, S(16), S(16), LR_DEFAULTCOLOR);
    wc.hbrBackground = CreateSolidBrush(RGB(243, 243, 243));
    wc.lpszClassName = L"B4BPaletteEditor";
    if (!RegisterClassExW(&wc)) return 1;

    HWND hwnd = create_main_window(inst);
    if (!hwnd) return 1;
    {
        wchar_t mb[8] = {0};
        GetPrivateProfileStringW(L"window", L"max", L"0", mb, 8, g_ini_path);
        ShowWindow(hwnd, wcscmp(mb, L"1") == 0 ? SW_SHOWMAXIMIZED : show);
    }
    UpdateWindow(hwnd);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}

