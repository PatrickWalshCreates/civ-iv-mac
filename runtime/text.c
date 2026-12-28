// SPDX-License-Identifier: GPL-3.0-or-later
// Text conversion and the locale functions: windows-1252, US English.
#include "win.h"
#include <ctype.h>
#include <wctype.h>

static const u16 hi[32] = {0x20ac, 0x81, 0x201a, 0x192, 0x201e, 0x2026, 0x2020, 0x2021, 0x2c6, 0x2030, 0x160, 0x2039, 0x152, 0x8d, 0x17d, 0x8f,
    0x90, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x2dc, 0x2122, 0x161, 0x203a, 0x153, 0x9d, 0x17e, 0x178};
u16 cp_to_u16(u8 c) { return c >= 0x80 && c < 0xa0 ? hi[c - 0x80] : c; }
u8 u16_to_cp(u16 w, bool *lost) {
    if (w < 0x80 || (w >= 0xa0 && w < 0x100)) return (u8)w;
    for (int k = 0; k < 32; k++) if (hi[k] == w) return 0x80 + k;
    if (lost) *lost = true;
    return '?';
}
static char *enc(char *o, char *end, u32 u) {
    if (u < 0x80) { if (o < end) *o++ = u; }
    else if (u < 0x800) { if (o + 1 < end) { *o++ = 0xc0 | u >> 6; *o++ = 0x80 | (u & 63); } }
    else if (u < 0x10000) { if (o + 2 < end) { *o++ = 0xe0 | u >> 12; *o++ = 0x80 | (u >> 6 & 63); *o++ = 0x80 | (u & 63); } }
    else if (o + 3 < end) { *o++ = 0xf0 | u >> 18; *o++ = 0x80 | (u >> 12 & 63); *o++ = 0x80 | (u >> 6 & 63); *o++ = 0x80 | (u & 63); }
    return o;
}
static u32 dec(const u8 **p) {
    u32 c = *(*p)++;
    int n = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
    if (n) { c &= 0x3f >> n; while (n-- && (**p & 0xc0) == 0x80) c = c << 6 | (*(*p)++ & 63); }
    return c;
}
char *utf8_a(const char *s, char *out, size_t n) { char *o = out; for (; s && *s; s++) o = enc(o, out + n - 1, cp_to_u16((u8)*s)); *o = 0; return out; }
char *utf8_w(const u16 *s, char *out, size_t n) {
    char *o = out;
    for (; s && *s; s++) { u32 u = *s; if (u >= 0xd800 && u < 0xdc00 && s[1] >= 0xdc00) u = 0x10000 + ((u & 0x3ff) << 10 | (*++s & 0x3ff)); o = enc(o, out + n - 1, u); }
    *o = 0; return out;
}
u32 put_a(const char *s, char *out, u32 n) { const u8 *p = (const u8 *)s; u32 k = 0; while (*p) { u32 u = dec(&p); if (out && k + 1 < n) out[k] = u16_to_cp(u, NULL); k++; } if (out && n) out[k < n ? k : n - 1] = 0; return k; }
u32 put_w(const char *s, u16 *out, u32 n) {
    const u8 *p = (const u8 *)s; u32 k = 0;
    while (*p) { u32 u = dec(&p); if (u > 0xffff) { if (out && k + 2 < n) out[k] = 0xd7c0 + (u >> 10); k++; u = 0xdc00 | (u & 0x3ff); } if (out && k + 1 < n) out[k] = u; k++; }
    if (out && n) out[k < n ? k : n - 1] = 0;
    return k;
}
u32 wlen(const u16 *s) { u32 n = 0; while (s && s[n]) n++; return n; }

API(kernel32, MultiByteToWideChar, 6) {                     // cp, flags, src, n, dst, dn
    const u8 *s = P(a[2]); u16 *d = P(a[4]); i32 n = a[3];
    if (!s) return 0;
    if (n < 0) n = (i32)strlen((char *)s) + 1;
    u32 k = 0;
    if (a[0] == 65001) { const u8 *e = s + n; while (s < e) { u32 u = dec(&s); if (a[5]) { if (k >= a[5]) { set_error(c, 122); return 0; } d[k] = u; } k++; } return k; }
    if (!a[5]) return n;
    for (; k < (u32)n; k++) { if (k >= a[5]) { set_error(c, 122); return 0; } d[k] = cp_to_u16(s[k]); }
    return k;
}
API(kernel32, WideCharToMultiByte, 8) {                     // cp, flags, src, n, dst, dn, default, used
    const u16 *s = P(a[2]); char *d = P(a[4]); i32 n = a[3]; bool lost = false;
    if (!s) return 0;
    if (n < 0) n = wlen(s) + 1;
    u32 k = 0;
    if (a[0] == 65001) { for (i32 j = 0; j < n; j++) { char t[4]; u32 m = (u32)(enc(t, t + 4, s[j]) - t); if (a[5]) { if (k + m > a[5]) { set_error(c, 122); return 0; } memcpy(d + k, t, m); } k += m; } return k; }
    for (; k < (u32)n; k++) { u8 v = u16_to_cp(s[k], &lost); if (a[5]) { if (k >= a[5]) { set_error(c, 122); return 0; } d[k] = lost && v == '?' && a[6] ? *S(a[6]) : v; } }
    if (a[7]) w32(a[7], lost);
    return k;
}
API(kernel32, GetACP, 0) { return 1252; }
API(kernel32, GetOEMCP, 0) { return 437; }
API(kernel32, GetConsoleCP, 0) { return 437; }
API(kernel32, GetConsoleOutputCP, 0) { return 437; }
API(kernel32, IsValidCodePage, 1) { return a[0] == 1252 || a[0] == 437 || a[0] == 65001; }
API(kernel32, IsValidLocale, 2) { return 1; }
API(kernel32, GetCPInfo, 2) { memset(P(a[1]), 0, 20); w32(a[1], 1); M[a[1] + 4] = '?'; return 1; }
API(kernel32, IsDBCSLeadByte, 1) { return 0; }
API(kernel32, IsDBCSLeadByteEx, 2) { return 0; }
API(kernel32, GetThreadLocale, 0) { return 0x409; }
API(kernel32, GetUserDefaultLCID, 0) { return 0x409; }
API(kernel32, GetSystemDefaultLCID, 0) { return 0x409; }
API(kernel32, GetUserDefaultLangID, 0) { return 0x409; }
API(kernel32, EnumSystemLocalesA, 2) { u32 s = gstr("00000409"); guest_call(a[0], 1, s); return 1; }
static const char *locale(u32 t) {
    switch (t & 0xffff) {
    case 1: case 9: return "0409"; case 2: return "English (United States)"; case 0x1001: return "English"; case 3: return "ENU"; case 4: return "English"; case 5: return "1"; case 6: return "United States"; case 0x1002: return "United States"; case 7: return "USA"; case 8: return "United States"; case 10: return "1";
    case 0x0b: return "437"; case 0x1004: return "1252"; case 0x0c: return ","; case 0x0d: return "1"; case 0x0e: return "."; case 0x0f: return ","; case 0x10: return "3;0"; case 0x11: return "2"; case 0x12: return "1";
    case 0x14: return "$"; case 0x15: return "USD"; case 0x16: return "."; case 0x17: return ","; case 0x18: return "3;0"; case 0x19: return "2"; case 0x1a: return "2"; case 0x1b: return "0"; case 0x1c: return "0"; case 0x1d: return "/"; case 0x1e: return ":"; case 0x1f: return "M/d/yyyy"; case 0x20: return "dddd, MMMM dd, yyyy"; case 0x1003: return "h:mm:ss tt"; case 0x21: return "0"; case 0x22: return "0"; case 0x23: return "0"; case 0x24: return "1"; case 0x25: return "0"; case 0x26: return "0"; case 0x27: return "0"; case 0x28: return "AM"; case 0x29: return "PM";
    case 0x50: return ""; case 0x51: return "-"; case 0x52: return "3"; case 0x53: return "0"; case 0x54: return "0"; case 0x55: return "0"; case 0x56: return "0"; case 0x57: return "0"; case 0x59: return "en"; case 0x5a: return "US"; case 0x1009: return "1"; case 0x100a: return "0"; case 0x100b: return "0"; case 0x100c: return "6";
    }
    static const char *days[] = {"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"}, *mon[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
    static __thread char s[4];
    t &= 0xffff;
    if (t >= 0x2a && t <= 0x30) return days[t - 0x2a];
    if (t >= 0x31 && t <= 0x37) { memcpy(s, days[t - 0x31], 3); return s; }
    if (t >= 0x38 && t <= 0x43) return mon[t - 0x38];
    if (t >= 0x44 && t <= 0x4f) { memcpy(s, mon[t - 0x44], 3); return s; }
    return "";
}
API(kernel32, GetLocaleInfoA, 4) {
    const char *v = locale(a[1]);
    if (a[1] & 0x20000000) { if (a[3]) w32(a[2], (u32)strtoul(v, NULL, (a[1] & 0xffff) == 1 || (a[1] & 0xffff) == 9 ? 16 : 10)); return 4; }
    u32 n = (u32)strlen(v) + 1;
    if (!a[3]) return n;
    if (n > a[3]) { set_error(c, 122); return 0; }
    memcpy(P(a[2]), v, n); return n;
}
API(kernel32, GetLocaleInfoW, 4) {
    const char *v = locale(a[1]);
    if (a[1] & 0x20000000) { if (a[3]) w32(a[2], (u32)strtoul(v, NULL, (a[1] & 0xffff) == 1 || (a[1] & 0xffff) == 9 ? 16 : 10)); return 2; }
    u32 n = (u32)strlen(v) + 1;
    if (!a[3]) return n;
    if (n > a[3]) { set_error(c, 122); return 0; }
    return put_w(v, P(a[2]), a[3]) + 1;
}
static u16 up(u16 w) { if (w < 0x80) return w >= 'a' && w <= 'z' ? w - 32 : w; if ((w >= 0xe0 && w <= 0xfe && w != 0xf7)) return w - 32; if (w == 0xff) return 0x178; if (w == 0x161 || w == 0x153 || w == 0x17e) return w - 1; return w; }
static u16 down(u16 w) { if (w < 0x80) return w >= 'A' && w <= 'Z' ? w + 32 : w; if ((w >= 0xc0 && w <= 0xde && w != 0xd7)) return w + 32; if (w == 0x178) return 0xff; if (w == 0x160 || w == 0x152 || w == 0x17d) return w + 1; return w; }
static u16 ctype1(u16 w) {
    u16 t = 0;
    if (w < 0x20 || (w >= 0x7f && w < 0xa0)) t |= 0x20;
    if (w == ' ' || (w >= 9 && w <= 13) || w == 0xa0) t |= 8;
    if (w == ' ' || w == 9 || w == 0xa0) t |= 0x40;
    if (w >= '0' && w <= '9') t |= 4 | 0x80;
    if ((w >= 'a' && w <= 'f') || (w >= 'A' && w <= 'F')) t |= 0x80;
    if (down(w) != w) t |= 1 | 0x100;
    else if (up(w) != w || w == 0xdf) t |= 2 | 0x100;
    else if (w > 0xff && iswalpha(w)) t |= 0x100;
    if (!t && w < 0x2100) t |= 0x10;
    return t;
}
API(kernel32, GetStringTypeW, 4) { const u16 *s = P(a[1]); u32 n = (i32)a[2] < 0 ? wlen(s) + 1 : a[2]; for (u32 k = 0; k < n; k++) w16(a[3] + 2 * k, a[0] == 1 ? ctype1(s[k]) : 0); return 1; }
API(kernel32, GetStringTypeA, 5) { const u8 *s = P(a[2]); u32 n = (i32)a[3] < 0 ? (u32)strlen((char *)s) + 1 : a[3]; for (u32 k = 0; k < n; k++) w16(a[4] + 2 * k, a[1] == 1 ? ctype1(cp_to_u16(s[k])) : 0); return 1; }
API(kernel32, LCMapStringW, 6) {
    const u16 *s = P(a[2]); u32 n = (i32)a[3] < 0 ? wlen(s) + 1 : a[3];
    if (a[1] & 0x400) { if (a[5]) memcpy(P(a[4]), s, 2 * n); return 2 * n; }
    if (!a[5]) return n;
    if (n > a[5]) { set_error(c, 122); return 0; }
    for (u32 k = 0; k < n; k++) w16(a[4] + 2 * k, a[1] & 0x200 ? up(s[k]) : a[1] & 0x100 ? down(s[k]) : s[k]);
    return n;
}
API(kernel32, LCMapStringA, 6) {
    const u8 *s = P(a[2]); u32 n = (i32)a[3] < 0 ? (u32)strlen((char *)s) + 1 : a[3];
    if (!a[5]) return n;
    if (n > a[5]) { set_error(c, 122); return 0; }
    for (u32 k = 0; k < n; k++) { u16 w = cp_to_u16(s[k]); M[a[4] + k] = u16_to_cp(a[1] & 0x200 ? up(w) : a[1] & 0x100 ? down(w) : w, NULL); }
    return n;
}
static int cmpw(const u16 *x, u32 n, const u16 *y, u32 m, u32 fl) {
    for (u32 k = 0; k < n && k < m; k++) {                   // letters first without case, as Windows sorts
        u16 p = down(x[k]), q = down(y[k]);
        if (p != q) return p < q ? 1 : 3;
    }
    if (n != m) return n < m ? 1 : 3;
    if (!(fl & 1)) for (u32 k = 0; k < n; k++) if (x[k] != y[k]) return x[k] > y[k] ? 1 : 3;
    return 2;
}
API(kernel32, CompareStringW, 6) { return cmpw(P(a[2]), (i32)a[3] < 0 ? wlen(P(a[2])) : a[3], P(a[4]), (i32)a[5] < 0 ? wlen(P(a[4])) : a[5], a[1]); }
API(kernel32, CompareStringA, 6) {
    u32 n = (i32)a[3] < 0 ? (u32)strlen(S(a[2])) : a[3], m = (i32)a[5] < 0 ? (u32)strlen(S(a[4])) : a[5];
    u16 *x = malloc(2 * (n + m) + 2), *y = x + n;
    for (u32 k = 0; k < n; k++) x[k] = cp_to_u16(M[a[2] + k]);
    for (u32 k = 0; k < m; k++) y[k] = cp_to_u16(M[a[4] + k]);
    int r = cmpw(x, n, y, m, a[1]); free(x); return r;
}
API(kernel32, lstrlenA, 1) { return a[0] ? (u32)strlen(S(a[0])) : 0; }
API(kernel32, lstrlenW, 1) { return wlen(P(a[0])); }
API(kernel32, lstrcatA, 2) { strcat(S(a[0]), S(a[1])); return a[0]; }
API(kernel32, lstrcpyA, 2) { strcpy(S(a[0]), S(a[1])); return a[0]; }
API(kernel32, lstrcmpiA, 2) { return strcasecmp(S(a[0]), S(a[1])); }
API(kernel32, FoldStringW, 5) { const u16 *s = P(a[1]); u32 n = (i32)a[2] < 0 ? wlen(s) + 1 : a[2]; if (a[4]) memcpy(P(a[3]), s, 2 * n); return n; }

// a date or time picture: h hh H HH m mm s ss t tt, d dd ddd dddd M MM MMM MMMM y yy yyyy, 'text'
static void picture(const char *f, struct tm *t, char *o, size_t n) {
    size_t k = 0; o[0] = 0;
    static const char *D[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    while (*f && k + 20 < n) {
        if (*f == '\'') { f++; while (*f && *f != '\'') o[k++] = *f++; if (*f) f++; o[k] = 0; continue; }
        int r = 1; while (f[r] == *f) r++;
        int h12 = t->tm_hour % 12 ? t->tm_hour % 12 : 12;
        switch (*f) {
        case 'h': k += sprintf(o + k, r > 1 ? "%02d" : "%d", h12); break;
        case 'H': k += sprintf(o + k, r > 1 ? "%02d" : "%d", t->tm_hour); break;
        case 'm': k += sprintf(o + k, r > 1 ? "%02d" : "%d", t->tm_min); break;
        case 's': k += sprintf(o + k, r > 1 ? "%02d" : "%d", t->tm_sec); break;
        case 't': k += sprintf(o + k, "%s", r > 1 ? t->tm_hour < 12 ? "AM" : "PM" : t->tm_hour < 12 ? "A" : "P"); break;
        case 'd': k += r > 3 ? sprintf(o + k, "%s", D[t->tm_wday]) : r == 3 ? sprintf(o + k, "%.3s", D[t->tm_wday]) : sprintf(o + k, r > 1 ? "%02d" : "%d", t->tm_mday); break;
        case 'M': k += r > 3 ? sprintf(o + k, "%s", locale(0x38 + t->tm_mon)) : r == 3 ? sprintf(o + k, "%.3s", locale(0x38 + t->tm_mon)) : sprintf(o + k, r > 1 ? "%02d" : "%d", t->tm_mon + 1); break;
        case 'y': k += r > 2 ? sprintf(o + k, "%d", t->tm_year + 1900) : sprintf(o + k, "%02d", t->tm_year % 100); break;
        default: for (int j = 0; j < r; j++) o[k++] = *f;
        }
        f += r; o[k] = 0;
    }
}
static struct tm st_tm(u32 st) {
    struct tm t = {0};
    if (!st) { time_t n = time(NULL); localtime_r(&n, &t); return t; }
    t.tm_year = r16(st) - 1900; t.tm_mon = r16(st + 2) - 1; t.tm_wday = r16(st + 4); t.tm_mday = r16(st + 6); t.tm_hour = r16(st + 8); t.tm_min = r16(st + 10); t.tm_sec = r16(st + 12);
    return t;
}
static u32 date(Ctx *c, u32 *a, bool date, bool wide) {     // locale, flags, time, format, out, n
    char f[128], o[256];
    if (a[3]) { if (wide) utf8_w(P(a[3]), f, 128); else snprintf(f, 128, "%s", S(a[3])); }
    else strcpy(f, date ? a[1] & 2 ? "dddd, MMMM dd, yyyy" : "M/d/yyyy" : a[1] & 2 ? "h:mm tt" : "h:mm:ss tt");
    struct tm t = st_tm(a[2]);
    picture(f, &t, o, sizeof o);
    u32 n = (u32)strlen(o) + 1;
    if (!a[5]) return n;
    if (n > a[5]) { set_error(c, 122); return 0; }
    if (wide) put_w(o, P(a[4]), a[5]); else memcpy(P(a[4]), o, n);
    return n;
}
API(kernel32, GetTimeFormatA, 6) { return date(c, a, false, false); }
API(kernel32, GetTimeFormatW, 6) { return date(c, a, false, true); }
API(kernel32, GetDateFormatA, 6) { return date(c, a, true, false); }
API(kernel32, GetDateFormatW, 6) { return date(c, a, true, true); }

int wfmt(Ctx *c, char *out, const char *f, const u32 *v) {   // wsprintf: no floating point
    char *o = out;
    while (*f) {
        if (*f != '%') { *o++ = *f++; continue; }
        char spec[32]; int n = 0; bool l = false, w = false, h = false; spec[n++] = *f++;
        while (*f && strchr("-+ #0123456789.*", *f) && n < 20) { if (*f == '*') n += sprintf(spec + n, "%d", (i32)*v++); else spec[n++] = *f; f++; }
        while (*f == 'l' || *f == 'h' || *f == 'w' || *f == 'I') { if (*f == 'l') l = true; if (*f == 'w') w = true; if (*f == 'h') h = true; if (*f == 'I') f += 2; f++; }
        char k = *f ? *f++ : '%';
        if (k == '%') *o++ = '%';
        else if (k == 's' || k == 'S') {
            u32 p = *v++; char b[1024];
            spec[n++] = 's'; spec[n] = 0;
            if (l || w || (k == 'S' && !h)) { u16 *s = P(p); int j = 0; for (; s && s[j] && j < 1023; j++) b[j] = u16_to_cp(s[j], NULL); b[j] = 0; o += sprintf(o, spec, b); }
            else o += sprintf(o, spec, p ? S(p) : "(null)");
        } else if (k == 'c' || k == 'C') { spec[n++] = 'c'; spec[n] = 0; o += sprintf(o, spec, *v++); }
        else { spec[n++] = k == 'p' ? 'X' : k; spec[n] = 0; o += sprintf(o, spec, *v++); }
    }
    *o = 0;
    return (int)(o - out);
}
API(user32, wsprintfA, 0) { return wfmt(c, S(a[0]), S(a[1]), a + 2); }
API(user32, wvsprintfA, 3) { return wfmt(c, S(a[0]), S(a[1]), P(a[2])); }
API(user32, CharLowerW, 1) { if (a[0] < 0x10000) return down(a[0]); for (u32 p = a[0]; r16(p); p += 2) w16(p, down(r16(p))); return a[0]; }
API(user32, CharUpperW, 1) { if (a[0] < 0x10000) return up(a[0]); for (u32 p = a[0]; r16(p); p += 2) w16(p, up(r16(p))); return a[0]; }
API(user32, CharUpperBuffW, 2) { for (u32 k = 0; k < a[1]; k++) w16(a[0] + 2 * k, up(r16(a[0] + 2 * k))); return a[1]; }
API(user32, CharLowerA, 1) { if (a[0] < 0x10000) return u16_to_cp(down(cp_to_u16(a[0])), NULL); for (u8 *p = P(a[0]); *p; p++) *p = u16_to_cp(down(cp_to_u16(*p)), NULL); return a[0]; }
API(user32, CharUpperA, 1) { if (a[0] < 0x10000) return u16_to_cp(up(cp_to_u16(a[0])), NULL); for (u8 *p = P(a[0]); *p; p++) *p = u16_to_cp(up(cp_to_u16(*p)), NULL); return a[0]; }
API(user32, IsCharAlphaW, 1) { return (ctype1(a[0]) & 0x100) != 0; }
API(user32, IsCharUpperW, 1) { return ctype1(a[0]) & 1; }
