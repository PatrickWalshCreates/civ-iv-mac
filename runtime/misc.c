// SPDX-License-Identifier: GPL-3.0-or-later
// advapi32 (the registry, in a text file), ole32, oleaut32, shell32, shlwapi, version, hapdbg, ws2_32.
#include "win.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wctype.h>

#define NAMED(ID, DLL, NAME, N)                                                                                \
    static u32 ID(Ctx *c, u32 *a);                                                                             \
    __attribute__((constructor)) static void reg_##ID(void) { static Api x = {DLL, NAME, N, ID}; api_add(&x); } \
    static u32 ID(Ctx *c, u32 *a)

// ---------------------------------------------------------------- registry
typedef struct Val { char *key, *name; u32 type, size; u8 *data; struct Val *next; } Val;
static Val *vals;
static char *keys[512]; static int nkeys;
static bool reg_read;
static void reg_put(const char *key, const char *name, u32 type, const void *d, u32 n) {
    Val **p = &vals;
    for (; *p; p = &(*p)->next) if (!strcasecmp((*p)->key, key) && !strcasecmp((*p)->name, name)) break;
    Val *v = *p;
    if (!v) { v = *p = calloc(1, sizeof *v); v->key = strdup(key); v->name = strdup(name); } else free(v->data);
    v->type = type; v->size = n; v->data = malloc(n + 1); memcpy(v->data, d, n);
}
static char *reg_file(char *o, size_t n) { snprintf(o, n, "%s/registry.txt", data_dir); return o; }
static void reg_load(void) {
    if (reg_read) return;
    reg_read = true;
    char p[1200], l[4096]; FILE *f = fopen(reg_file(p, sizeof p), "r");
    while (f && fgets(l, sizeof l, f)) {                     // key \t name \t type \t hex
        char *k = l, *n = strchr(k, '\t'), *t = n ? strchr(n + 1, '\t') : NULL, *h = t ? strchr(t + 1, '\t') : NULL;
        if (!h) continue;
        *n++ = *t++ = *h++ = 0;
        u8 b[2048]; u32 m = 0; unsigned x;
        while (m < sizeof b && sscanf(h + 2 * m, "%2x", &x) == 1) b[m++] = x;
        reg_put(k, n, atoi(t), b, m);
    }
    if (f) fclose(f);
    // where mods built on BUG, and some map scripts, look for the player's documents
    static const char *folders[][2] = {{"Personal", "C:\\Users\\Player\\Documents"}, {"AppData", "C:\\Users\\Player\\AppData"}, {"Local AppData", "C:\\Users\\Player\\LocalAppData"}};
    for (int k = 0; k < 3; k++) for (int u = 0; u < 2; u++)
        reg_put(u ? "HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\User Shell Folders" : "HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Folders", folders[k][0], 1, folders[k][1], (u32)strlen(folders[k][1]) + 1);
}
static void reg_save(void) {
    char p[1200]; FILE *f = fopen(reg_file(p, sizeof p), "w");
    if (!f) return;
    for (Val *v = vals; v; v = v->next) { fprintf(f, "%s\t%s\t%u\t", v->key, v->name, v->type); for (u32 k = 0; k < v->size; k++) fprintf(f, "%02x", v->data[k]); fputc('\n', f); }
    fclose(f);
}
static bool reg_exists(const char *k) { size_t n = strlen(k); for (Val *v = vals; v; v = v->next) if (!strncasecmp(v->key, k, n) && (!v->key[n] || v->key[n] == '\\')) return true; return false; }
static u32 reg_open(u32 root, const char *sub, u32 out, bool create) {
    reg_load();
    char k[600];
    const char *r = root == 0x80000000 ? "HKCR" : root == 0x80000001 ? "HKCU" : root == 0x80000002 ? "HKLM" : root == 0x80000003 ? "HKU" : root - 1 < (u32)nkeys ? keys[root - 1] : NULL;
    if (!r) return 6;
    snprintf(k, sizeof k, "%s%s%s", r, sub && *sub ? "\\" : "", sub ? sub : "");
    if (env("CIV_REG")) logf_("[registry] open %s%s", k, create ? " (create)" : reg_exists(k) ? "" : ": none");
    if (!create && !reg_exists(k)) { w32(out, 0); return 2; }
    for (int j = 0; j < nkeys; j++) if (!strcasecmp(keys[j], k)) { w32(out, j + 1); return 0; }
    if (nkeys == 512) return 8;
    keys[nkeys++] = strdup(k); w32(out, nkeys); return 0;
}
static const char *keyname(u32 h) { return h - 1 < (u32)nkeys ? keys[h - 1] : NULL; }
static char *W(u32 p, char *b, size_t n) { return p ? utf8_w(P(p), b, n) : NULL; }
API(advapi32, RegOpenKeyExA, 5) { return reg_open(a[0], S(a[1]), a[4], false); }
API(advapi32, RegOpenKeyExW, 5) { char t[512]; return reg_open(a[0], W(a[1], t, 512), a[4], false); }
API(advapi32, RegOpenKeyA, 3) { return reg_open(a[0], S(a[1]), a[2], false); }
API(advapi32, RegCreateKeyExA, 9) { if (a[8]) w32(a[8], 1); return reg_open(a[0], S(a[1]), a[7], true); }
API(advapi32, RegCreateKeyExW, 9) { char t[512]; if (a[8]) w32(a[8], 1); return reg_open(a[0], W(a[1], t, 512), a[7], true); }
API(advapi32, RegCreateKeyA, 3) { return reg_open(a[0], S(a[1]), a[2], true); }
API(advapi32, RegCloseKey, 1) { return 0; }
API(advapi32, RegFlushKey, 1) { return 0; }
API(advapi32, RegConnectRegistryA, 3) { return 53; }
static Val *reg_val(u32 h, const char *n) {
    const char *k = keyname(h); if (!k) return NULL;
    for (Val *v = vals; v; v = v->next) if (!strcasecmp(v->key, k) && !strcasecmp(v->name, n ? n : "")) return v;
    if (env("CIV_REG")) logf_("[registry] %s: no value %s", k, n ? n : "(default)");
    return NULL;
}
static u32 reg_get(Val *v, u32 type, u32 data, u32 size) {
    if (!v) return 2;
    if (type) w32(type, v->type);
    u32 room = size ? r32(size) : 0;
    if (size) w32(size, v->size);
    if (data) { if (room < v->size) return 234; memcpy(P(data), v->data, v->size); }
    return 0;
}
API(advapi32, RegQueryValueExA, 6) { return reg_get(reg_val(a[0], S(a[1])), a[3], a[4], a[5]); }
API(advapi32, RegQueryValueExW, 6) {
    char t[256]; Val *v = reg_val(a[0], W(a[1], t, 256)); if (!v) return 2;
    if (v->type != 1 && v->type != 2) return reg_get(v, a[3], a[4], a[5]);
    if (a[3]) w32(a[3], v->type);
    u32 room = a[5] ? r32(a[5]) : 0, n = v->size * 2;
    if (a[5]) w32(a[5], n);
    if (a[4]) { if (room < n) return 234; for (u32 k = 0; k < v->size; k++) w16(a[4] + 2 * k, cp_to_u16(v->data[k])); }
    return 0;
}
API(advapi32, RegQueryValueA, 4) { return 2; }
API(advapi32, RegSetValueExA, 6) { const char *k = keyname(a[0]); if (!k) return 6; reg_put(k, a[1] ? S(a[1]) : "", a[3], P(a[4]), a[5]); reg_save(); return 0; }
API(advapi32, RegSetValueExW, 6) { char t[256]; const char *k = keyname(a[0]); if (!k) return 6; const char *n = a[1] ? W(a[1], t, 256) : ""; if (a[3] == 1 || a[3] == 2) { u8 b[1024]; u32 m = a[5] / 2; if (m > 1024) m = 1024; for (u32 j = 0; j < m; j++) b[j] = u16_to_cp(r16(a[4] + 2 * j), NULL); reg_put(k, n, a[3], b, m); } else reg_put(k, n, a[3], P(a[4]), a[5]); reg_save(); return 0; }
API(advapi32, RegSetValueA, 5) { return 5; }
static u32 reg_del(u32 h, const char *n) { const char *k = keyname(h); for (Val **p = &vals; k && *p; p = &(*p)->next) if (!strcasecmp((*p)->key, k) && !strcasecmp((*p)->name, n ? n : "")) { *p = (*p)->next; reg_save(); return 0; } return 2; }
API(advapi32, RegDeleteValueA, 2) { return reg_del(a[0], S(a[1])); }
API(advapi32, RegDeleteValueW, 2) { char t[256]; return reg_del(a[0], W(a[1], t, 256)); }
API(advapi32, RegDeleteKeyA, 2) { return 5; }
API(advapi32, RegDeleteKeyW, 2) { return 5; }
API(advapi32, RegEnumKeyA, 4) { return 259; }
API(advapi32, RegEnumKeyExA, 8) { return 259; }
API(advapi32, RegEnumKeyExW, 8) { return 259; }
API(advapi32, RegEnumValueA, 8) { return 259; }
API(advapi32, RegEnumValueW, 8) { return 259; }
API(advapi32, RegQueryInfoKeyA, 12) { for (int k = 4; k < 11; k++) if (a[k]) w32(a[k], 0); return 0; }
API(advapi32, RegQueryInfoKeyW, 12) { for (int k = 4; k < 11; k++) if (a[k]) w32(a[k], 0); return 0; }
API(advapi32, RegLoadKeyA, 3) { return 5; }
API(advapi32, RegSaveKeyA, 3) { return 5; }
API(advapi32, GetUserNameA, 2) { u32 n = r32(a[1]); w32(a[1], 7); if (n < 7) return 0; strcpy(S(a[0]), "Player"); return 1; }
API(advapi32, OpenThreadToken, 4) { set_error(c, 1008); return 0; }
API(advapi32, SetThreadToken, 2) { return 1; }
API(advapi32, RevertToSelf, 0) { return 1; }

// ---------------------------------------------------------------- COM
API(ole32, CoInitialize, 1) { return 0; }
API(ole32, CoInitializeEx, 2) { return 0; }
API(ole32, CoUninitialize, 0) { return 0; }
API(ole32, CoTaskMemAlloc, 1) { return galloc(a[0]); }
API(ole32, CoTaskMemRealloc, 2) { return grealloc(a[0], a[1]); }
API(ole32, CoTaskMemFree, 1) { gfree(a[0]); return 0; }
API(ole32, CoCreateGuid, 1) { arc4random_buf(P(a[0]), 16); M[a[0] + 7] = (M[a[0] + 7] & 15) | 0x40; M[a[0] + 8] = (M[a[0] + 8] & 0x3f) | 0x80; return 0; }
API(ole32, CLSIDFromProgID, 2) { return 0x800401f3; }
API(ole32, StringFromCLSID, 2) {
    u32 g = a[0], s = galloc(80); char b[40];
    snprintf(b, 40, "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", r32(g), r16(g + 4), r16(g + 6), M[g + 8], M[g + 9], M[g + 10], M[g + 11], M[g + 12], M[g + 13], M[g + 14], M[g + 15]);
    put_w(b, P(s), 40); w32(a[1], s); return 0;
}
API(ole32, CreateBindCtx, 2) { w32(a[1], 0); return 0x80004001; }
API(ole32, CreateStreamOnHGlobal, 3) { logf_("[com] CreateStreamOnHGlobal"); w32(a[2], 0); return 0x80004001; }
static u32 ftm_add(Ctx *c, u32 *a) { u32 n = r32(a[0] + 4) + 1; w32(a[0] + 4, n); return n; }
// Windows' picture reader, as far as an add-on reads a PNG or BMP with it: factory, stream, decoder, frame and converter are one kind of object, as the
// methods used lie in different places of their tables. Words: table, references, data, length.
bool mac_image(const u8 *d, u32 n, u32 *w, u32 *h, u8 *o, u32 stride, u32 size);
static u32 wic_new(u32 from);
static u32 wic_rel(Ctx *c, u32 *a) { u32 n = r32(a[0] + 4) - 1; w32(a[0] + 4, n); if (!n) { gfree(r32(a[0] + 8)); gfree(a[0]); } return n; }
static u32 wic_make(Ctx *c, u32 *a) { w32(a[1], wic_new(0)); return 0; }                    // CreateStream, CreateFormatConverter
static u32 wic_mem(Ctx *c, u32 *a) { u32 p = galloc(a[2] + 1); if (!p) return 0x8007000e; memcpy(P(p), P(a[1]), a[2]); gfree(r32(a[0] + 8)); w32(a[0] + 8, p); w32(a[0] + 12, a[2]); return 0; }
static u32 wic_dec(Ctx *c, u32 *a) { u32 w, h; if (!a[1] || !mac_image(P(r32(a[1] + 8)), r32(a[1] + 12), &w, &h, NULL, 0, 0)) { w32(a[4], 0); return 0x88982f07; } w32(a[4], wic_new(a[1])); return 0; }
static u32 wic_frame(Ctx *c, u32 *a) { w32(a[2], a[1] ? 0 : wic_new(a[0])); return a[1] ? 0x80070057 : 0; }
static u32 wic_conv(Ctx *c, u32 *a) { static const u8 bgra[16] = {0x24, 0xc3, 0xdd, 0x6f, 3, 0x4e, 0xfe, 0x4b, 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 15}; if (memcmp(P(a[2]), bgra, 16)) return 0x88982f80; u32 t[3] = {a[0], r32(a[1] + 8), r32(a[1] + 12)}; return wic_mem(c, t); }
static u32 wic_size(Ctx *c, u32 *a) { u32 w, h; if (!mac_image(P(r32(a[0] + 8)), r32(a[0] + 12), &w, &h, NULL, 0, 0)) return 0x80004005; w32(a[1], w); w32(a[2], h); return 0; }
static u32 wic_copy(Ctx *c, u32 *a) { u32 w, h; return a[1] || !mac_image(P(r32(a[0] + 8)), r32(a[0] + 12), &w, &h, P(a[4]), a[2], a[3]) ? 0x80004005 : 0; }
static u32 wic_new(u32 from) {
    static u32 vt; if (!vt) { vt = galloc(4 * 40); memset(P(vt), 0, 160); static const struct { int at, n; HostFn f; } m[] = {{1, 1, ftm_add}, {2, 1, wic_rel}, {3, 3, wic_size}, {4, 5, wic_dec}, {7, 5, wic_copy}, {8, 8, wic_conv}, {10, 2, wic_make}, {13, 3, wic_frame}, {14, 2, wic_make}, {16, 3, wic_mem}}; for (u32 k = 0; k < sizeof m / sizeof *m; k++) w32(vt + 4 * m[k].at, thunk("WIC", m[k].n, m[k].f)); }
    u32 o = galloc(16); w32(o, vt); w32(o + 4, 1); w32(o + 8, 0); w32(o + 12, 0); if (from) { u32 t[3] = {o, r32(from + 8), r32(from + 12)}; wic_mem(NULL, t); } return o;
}
API(ole32, CoCreateInstance, 5) {                            // XML documents, from the game's own msxml3
    u32 cl = a[0];
    logf_("[com] create {%08X-%04X-%04X}", r32(cl), r16(cl + 4), r16(cl + 6));
    w32(a[4], 0);
    if (r32(a[3]) == 0xec5ec8a9) { w32(a[4], wic_new(0)); return 0; }
    static const u8 fid[16] = {1, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46};
    Module *m = module_load("msxml3.dll");
    u32 get = m ? module_proc(m, "DllGetClassObject") : 0;
    if (!get) return 0x80040154;
    u32 t = galloc(32); memcpy(P(t), fid, 16);
    u32 r = guest_call(get, 3, cl, t, t + 16), f = r32(t + 16);
    gfree(t);
    if (r || !f) return 0x80040154;
    r = guest_method(f, 3, 3, a[1], a[3], a[4]);
    guest_method(f, 2, 0);
    return r;
}
// The free-threaded marshaler: an IUnknown that answers for itself. Nothing is marshalled here.
static u32 ftm_qi(Ctx *c, u32 *a) { static const u8 unk[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46}; if (memcmp(P(a[1]), unk, 16)) { w32(a[2], 0); return 0x80004002; } w32(a[2], a[0]); w32(a[0] + 4, r32(a[0] + 4) + 1); return 0; }
static u32 ftm_rel(Ctx *c, u32 *a) { u32 n = r32(a[0] + 4) - 1; w32(a[0] + 4, n); if (!n) gfree(a[0]); return n; }
API(ole32, CoCreateFreeThreadedMarshaler, 2) {
    static u32 vt; if (!vt) { vt = galloc(12); w32(vt, thunk("FTM.QueryInterface", 3, ftm_qi)); w32(vt + 4, thunk("FTM.AddRef", 1, ftm_add)); w32(vt + 8, thunk("FTM.Release", 1, ftm_rel)); }
    u32 o = galloc(8); w32(o, vt); w32(o + 4, 1); w32(a[1], o); return 0;
}
// BSTR: the length in bytes lies before the text
static u32 bstr(const void *s, u32 bytes) { u32 p = galloc(bytes + 6); w32(p, bytes); if (s) memcpy(P(p + 4), s, bytes); return p + 4; }
static void bfree(u32 b) { if (b) gfree(b - 4); }
API(oleaut32, SysAllocString, 1) { return a[0] ? bstr(P(a[0]), 2 * wlen(P(a[0]))) : 0; }
API(oleaut32, SysAllocStringLen, 2) { return bstr(P(a[0]), 2 * a[1]); }
API(oleaut32, SysAllocStringByteLen, 2) { return bstr(P(a[0]), a[1]); }
API(oleaut32, SysReAllocStringLen, 3) { u32 o = r32(a[0]); w32(a[0], bstr(P(a[1]), 2 * a[2])); bfree(o); return 1; }
API(oleaut32, SysFreeString, 1) { bfree(a[0]); return 0; }
API(oleaut32, SysStringLen, 1) { return a[0] ? r32(a[0] - 4) / 2 : 0; }
API(oleaut32, SysStringByteLen, 1) { return a[0] ? r32(a[0] - 4) : 0; }
API(oleaut32, VariantInit, 1) { memset(P(a[0]), 0, 16); return 0; }
static u32 vclear(u32 v) { u16 t = r16(v); u32 p = r32(v + 8); if (t == 8) bfree(p); else if ((t == 9 || t == 13) && p) guest_method(p, 2, 0); memset(P(v), 0, 16); return 0; }
API(oleaut32, VariantClear, 1) { return vclear(a[0]); }
static u32 vcopy(u32 d, u32 s) {
    u8 t[16]; memcpy(t, P(s), 16); if (d == s) return 0; vclear(d);
    u16 k = *(u16 *)t; u32 p = *(u32 *)(t + 8);
    if (k == 8 && p) { p = bstr(P(p), r32(p - 4)); *(u32 *)(t + 8) = p; } else if ((k == 9 || k == 13) && p) guest_method(p, 1, 0);
    memcpy(P(d), t, 16); return 0;
}
API(oleaut32, VariantCopy, 2) { return vcopy(a[0], a[1]); }
API(oleaut32, VariantCopyInd, 2) { u32 s = a[1]; if (r16(s) == 0x400c) s = r32(s + 8); else if (r16(s) & 0x4000) { u16 k = r16(s) & 0xfff; u32 p = r32(s + 8), t = galloc(16); w16(t, k); if (k == 2 || k == 11) w16(t + 8, r16(p)); else if (k == 5 || k == 7) w64(t + 8, r64(p)); else w32(t + 8, r32(p)); vcopy(a[0], t); gfree(t); return 0; } return vcopy(a[0], s); }
static u32 vchange(u32 d, u32 s, u16 want) {
    u16 k = r16(s); char b[512]; double x = 0; bool num = true;
    if (k == want) return vcopy(d, s);
    switch (k) {
    case 0: x = 0; break; case 2: x = (int16_t)r16(s + 8); break; case 3: x = (i32)r32(s + 8); break; case 4: x = rf(s + 8); break; case 5: { u64 v = r64(s + 8); memcpy(&x, &v, 8); break; }
    case 11: x = r16(s + 8) ? -1 : 0; break; case 17: x = M[s + 8]; break; case 19: x = r32(s + 8); break;
    case 8: if (want != 8) { char *e; x = strtod(utf8_w(P(r32(s + 8)), b, sizeof b), &e); num = *b && !*e; if (want == 11 && !strcasecmp(b, "true")) x = -1, num = true; if (want == 11 && !strcasecmp(b, "false")) x = 0, num = true; } break;
    default: num = false;
    }
    if (!num) return 0x80020005;
    if (want == 8) {
        if (k == 0) *b = 0; else if (k == 11) strcpy(b, x ? "True" : "False"); else snprintf(b, sizeof b, k == 4 ? "%.7g" : "%.15g", x);
        u16 w[512]; u32 n = put_w(b, w, 512); vclear(d); w32(d, 8); w32(d + 8, bstr(w, 2 * n)); return 0;
    }
    vclear(d); w16(d, want);
    switch (want) { case 2: w16(d + 8, (int16_t)x); break; case 3: w32(d + 8, (i32)rint(x)); break; case 4: wf(d + 8, x); break; case 5: { u64 v; memcpy(&v, &x, 8); w64(d + 8, v); break; } case 11: w16(d + 8, x ? 0xffff : 0); break; case 17: M[d + 8] = x; break; case 19: w32(d + 8, (u32)x); break; default: w16(d, 0); return 0x80020005; }
    return 0;
}
API(oleaut32, VariantChangeType, 4) { return vchange(a[0], a[1], a[3]); }
API(oleaut32, VariantChangeTypeEx, 5) { return vchange(a[0], a[1], a[4]); }
static u32 sa_make(u16 vt, u32 lo, u32 n) { static const u8 sz[24] = {0, 0, 2, 4, 4, 8, 8, 8, 4, 4, 4, 2, 16, 4, 16, 0, 1, 1, 2, 4, 8, 8, 4, 4}; u32 e = vt < 24 ? sz[vt] : 4, p = galloc(40) + 16; w16(p, 1); w16(p + 2, vt == 8 ? 0x100 : vt == 12 ? 0x800 : 0x80); w32(p + 4, e); w32(p + 12, galloc(e * n + 1)); w32(p + 16, n); w32(p + 20, lo); w32(p - 4, vt); return p; }
API(oleaut32, SafeArrayCreateVector, 3) { return sa_make(a[0], a[1], a[2]); }
API(oleaut32, SafeArrayCreate, 3) { return a[1] == 1 ? sa_make(a[0], r32(a[2] + 4), r32(a[2])) : 0; }
API(oleaut32, SafeArrayAccessData, 2) { w32(a[1], r32(a[0] + 12)); w32(a[0] + 8, r32(a[0] + 8) + 1); return 0; }
API(oleaut32, SafeArrayUnaccessData, 1) { w32(a[0] + 8, r32(a[0] + 8) - 1); return 0; }
API(oleaut32, SafeArrayDestroy, 1) { if (a[0]) { gfree(r32(a[0] + 12)); gfree(a[0] - 16); } return 0; }
API(oleaut32, SafeArrayGetDim, 1) { return r16(a[0]); }
API(oleaut32, SafeArrayGetElemsize, 1) { return r32(a[0] + 4); }
API(oleaut32, SafeArrayGetLBound, 3) { w32(a[2], r32(a[0] + 20)); return 0; }
API(oleaut32, SafeArrayGetUBound, 3) { w32(a[2], r32(a[0] + 20) + r32(a[0] + 16) - 1); return 0; }
API(oleaut32, SetErrorInfo, 2) { return 0; }
API(oleaut32, GetErrorInfo, 2) { w32(a[1], 0); return 1; }
API(oleaut32, CreateErrorInfo, 1) { w32(a[0], 0); return 0x80004005; }
API(oleaut32, LoadTypeLib, 2) { w32(a[1], 0); return 0x80029c4a; }
API(oleaut32, LoadRegTypeLib, 5) { w32(a[4], 0); return 0x8002801d; }
#define ORD(DLL, NUM, NAME, N) NAMED(DLL##_o##NUM, #DLL, "#" #NUM, N) { return DLL##_##NAME(c, a); }
ORD(oleaut32, 2, SysAllocString, 1) ORD(oleaut32, 3, SysReAllocStringLen, 3) ORD(oleaut32, 4, SysAllocStringLen, 2) ORD(oleaut32, 6, SysFreeString, 1) ORD(oleaut32, 7, SysStringLen, 1)
ORD(oleaut32, 8, VariantInit, 1) ORD(oleaut32, 9, VariantClear, 1) ORD(oleaut32, 10, VariantCopy, 2) ORD(oleaut32, 11, VariantCopyInd, 2) ORD(oleaut32, 12, VariantChangeType, 4) ORD(oleaut32, 147, VariantChangeTypeEx, 5)
ORD(oleaut32, 15, SafeArrayCreate, 3) ORD(oleaut32, 16, SafeArrayDestroy, 1) ORD(oleaut32, 17, SafeArrayGetDim, 1) ORD(oleaut32, 18, SafeArrayGetElemsize, 1) ORD(oleaut32, 19, SafeArrayGetUBound, 3) ORD(oleaut32, 20, SafeArrayGetLBound, 3)
ORD(oleaut32, 23, SafeArrayAccessData, 2) ORD(oleaut32, 24, SafeArrayUnaccessData, 1) ORD(oleaut32, 149, SysStringByteLen, 1) ORD(oleaut32, 150, SysAllocStringByteLen, 2) ORD(oleaut32, 161, LoadTypeLib, 2) ORD(oleaut32, 162, LoadRegTypeLib, 5)
ORD(oleaut32, 200, GetErrorInfo, 2) ORD(oleaut32, 201, SetErrorInfo, 2) ORD(oleaut32, 202, CreateErrorInfo, 1) ORD(oleaut32, 411, SafeArrayCreateVector, 3)
NAMED(oleaut32_o314, "oleaut32", "#314", 4) {                // VarBstrCmp
    u32 x = a[0], y = a[1], n = x ? r32(x - 4) / 2 : 0, m = y ? r32(y - 4) / 2 : 0;
    for (u32 k = 0; k < n && k < m; k++) { u16 p = r16(x + 2 * k), q = r16(y + 2 * k); if (a[3] & 1) p = towlower(p), q = towlower(q); if (p != q) return p < q ? 0 : 2; }
    return n < m ? 0 : n > m ? 2 : 1;
}

// ---------------------------------------------------------------- shell32, shlwapi, version
static const char *special(u32 k) {
    switch (k & 0xff) {
    case 5: return "C:\\Users\\Player\\Documents"; case 0x1a: return "C:\\Users\\Player\\AppData"; case 0x1c: return "C:\\Users\\Player\\LocalAppData"; case 0x23: return "C:\\Users\\Player\\ProgramData";
    case 0x24: return "C:\\Windows"; case 0x25: return "C:\\Windows\\System32"; case 0x26: return "C:\\Program Files"; case 0x14: return "C:\\Windows\\Fonts"; case 0x2e: return "C:\\Users\\Player\\Documents";
    }
    return "C:\\Users\\Player\\Desktop";
}
static void make_special(const char *w) { char h[1200]; host_path(w, h, sizeof h); mkdir(h, 0755); }
API(shell32, SHGetSpecialFolderPathA, 4) { const char *p = special(a[2]); make_special(p); strcpy(S(a[1]), p); return 1; }
API(shell32, SHGetSpecialFolderPathW, 4) { const char *p = special(a[2]); make_special(p); put_w(p, P(a[1]), 260); return 1; }
API(shell32, SHGetFolderPathW, 5) { const char *p = special(a[1]); make_special(p); put_w(p, P(a[4]), 260); return 0; }
API(shell32, SHGetFolderPathA, 5) { const char *p = special(a[1]); make_special(p); strcpy(S(a[4]), p); return 0; }
API(shell32, ShellExecuteA, 6) { const char *s = S(a[2]); if (s && (!strncasecmp(s, "http://", 7) || !strncasecmp(s, "https://", 8))) mac_open_url(s); else logf_("[shell] not opened: %s", s ? s : ""); return 42; }
API(shell32, DragAcceptFiles, 2) { return 0; }
API(shlwapi, StrCmpW, 2) { const u16 *x = P(a[0]), *y = P(a[1]); while (*x && *x == *y) x++, y++; return *x - *y; }
API(shlwapi, StrCmpNIW, 3) { const u16 *x = P(a[0]), *y = P(a[1]); for (u32 n = a[2]; n--; x++, y++) { int d = towlower(*x) - towlower(*y); if (d || !*x) return d; } return 0; }
API(shlwapi, StrToIntW, 1) { char t[64]; return atoi(utf8_w(P(a[0]), t, 64)); }
API(shlwapi, PathFindExtensionW, 1) { u32 p = a[0], e = 0; for (; r16(p); p += 2) if (r16(p) == '.') e = p; else if (r16(p) == '\\') e = 0; return e ? e : p; }
API(shlwapi, PathFindFileNameW, 1) { u32 p = a[0], e = p; for (; r16(p); p += 2) if ((r16(p) == '\\' || r16(p) == '/' || r16(p) == ':') && r16(p + 2)) e = p + 2; return e; }
static bool is_url(const u16 *s) { u32 k = 0; while ((s[k] >= 'a' && s[k] <= 'z') || (s[k] >= 'A' && s[k] <= 'Z')) k++; return k > 1 && s[k] == ':'; }
API(shlwapi, PathIsURLW, 1) { return is_url(P(a[0])); }
API(shlwapi, UrlIsW, 2) { u16 *s = P(a[0]); return a[1] == 0 ? is_url(s) : a[1] == 3 ? is_url(s) && (s[0] | 32) == 'f' && (s[1] | 32) == 'i' : 0; }
API(shlwapi, UrlGetLocationW, 1) { return 0; }
static u32 url_out(const char *s, u32 p, u32 n) { u32 l = put_w(s, NULL, 0); if (r32(n) <= l) { w32(n, l + 1); return 0x80004003; } put_w(s, P(p), r32(n)); w32(n, l); return 0; }
API(shlwapi, UrlCreateFromPathW, 4) { char t[1024], u[1100]; utf8_w(P(a[0]), t, sizeof t); if (is_url(P(a[0]))) return url_out(t, a[1], a[2]), 1; for (char *p = t; *p; p++) if (*p == '\\') *p = '/'; snprintf(u, sizeof u, "file:///%s", t); return url_out(u, a[1], a[2]); }
API(shlwapi, UrlCanonicalizeW, 4) { char t[1024]; return url_out(utf8_w(P(a[0]), t, sizeof t), a[1], a[2]); }
API(shlwapi, PathCreateFromUrlW, 4) { char t[1024]; char *p = utf8_w(P(a[0]), t, sizeof t); if (!strncasecmp(p, "file:", 5)) { p += 5; while (*p == '/') p++; } for (char *q = p; *q; q++) if (*q == '/') *q = '\\'; return url_out(p, a[1], a[2]); }
API(shlwapi, UrlUnescapeW, 4) { char t[1024]; if (a[3] & 0x100000) return 0; return url_out(utf8_w(P(a[0]), t, sizeof t), a[1], a[2]); }
API(shlwapi, PathSearchAndQualifyW, 3) { char t[1024], f[1100]; full_win(utf8_w(P(a[0]), t, sizeof t), f, sizeof f); put_w(f, P(a[1]), a[2]); return 1; }
static u32 ver_find(const char *w) {                         // only for files of ours that are loaded
    const char *b = strrchr(w, '\\'); b = b ? b + 1 : w;
    for (Module *m = modules; m->name; m++) { const char *f = strrchr(m->file, '/'); f = f ? f + 1 : m->file; if (m->state && !strcasecmp(f, b)) return m->base; }
    return 0;
}
static u32 ver_res(const char *w, u32 *n) { u32 m = ver_find(w), e = m ? res_find(m, 16, 1, n) : 0; return e ? m + r32(e) : 0; }
API(version, GetFileVersionInfoSizeA, 2) { u32 n = 0; if (a[1]) w32(a[1], 0); if (!ver_res(S(a[0]), &n)) { set_error(c, 1813); return 0; } return n; }
API(version, GetFileVersionInfoA, 4) { u32 n = 0, r = ver_res(S(a[0]), &n); if (!r) return 0; memcpy(P(a[3]), P(r), n < a[2] ? n : a[2]); return 1; }
static u32 ver_walk(u32 b, const char *path, u32 *val, u32 *len) {   // block: length, value length, type, key, value, children
    while (*path == '\\') path++;
    u32 end = b + r16(b), p = b + 6; while (r16(p)) p += 2; p = b + ((p + 2 - b + 3) & ~3u);
    if (!*path) { *val = p; *len = r16(b + 2); return 1; }
    size_t n = strcspn(path, "\\");
    for (p = b + ((p - b + (r16(b + 4) ? 2 * r16(b + 2) : r16(b + 2)) + 3) & ~3u); p + 6 < end && r16(p); p = b + ((p - b + r16(p) + 3) & ~3u)) {
        char k[128]; utf8_w(P(p + 6), k, sizeof k);
        if (strlen(k) == n && !strncasecmp(k, path, n)) return ver_walk(p, path + n, val, len);
    }
    return 0;
}
API(version, VerQueryValueA, 4) {
    u32 v = 0, n = 0; const char *p = S(a[1]);
    if (!ver_walk(a[0], p, &v, &n)) return 0;
    if (!strncasecmp(p, "\\StringFileInfo", 15)) { char t[512]; v = gstr(utf8_w(P(v), t, sizeof t)); }
    w32(a[2], v); if (a[3]) w32(a[3], n); return 1;
}
NAMED(hap1, "hapdbg", "?Initialize@hapdbg@@YA_NH@Z", 0) { return 0; }
NAMED(hap2, "hapdbg", "?Uninitialize@hapdbg@@YAXXZ", 0) { return 0; }
NAMED(hap3, "hapdbg", "?WaitForConnection@hapdbg@@YA_NXZ", 0) { return 0; }
#define HAPS "AAV?$basic_string@DU?$char_traits@D@std@@V?$allocator@D@2@@std@@@Z"
NAMED(hap4, "hapdbg", "?OutputToDebugConsole@hapdbg@@YAX" HAPS, 0) { return 0; }
NAMED(hap5, "hapdbg", "?OutputToErrConsole@hapdbg@@YAX" HAPS, 0) { return 0; }

// ---------------------------------------------------------------- sockets. A socket is its Mac descriptor + 0x1000.
static __thread u32 werr;
#define FD(s) ((int)(s) - 0x1000)
static u32 wsa(int e) {
    switch (e) {
    case EINPROGRESS: case EWOULDBLOCK: return 10035; case EALREADY: return 10037; case EBADF: case ENOTSOCK: return 10038; case EMSGSIZE: return 10040; case EADDRINUSE: return 10048; case EADDRNOTAVAIL: return 10049;
    case ENETUNREACH: return 10051; case ECONNABORTED: return 10053; case ECONNRESET: case EPIPE: return 10054; case ENOBUFS: return 10055; case EISCONN: return 10056; case ENOTCONN: return 10057; case ETIMEDOUT: return 10060; case ECONNREFUSED: return 10061; case EHOSTUNREACH: return 10065; case EACCES: return 10013; case EINTR: return 10004; case EFAULT: return 10014;
    }
    return 10022;
}
static u32 sres(ssize_t r) { if (r < 0) { werr = wsa(errno); return INVALID; } return (u32)r; }
static struct sockaddr_in in_(u32 p) { struct sockaddr_in s = {sizeof s, AF_INET}; if (p) { memcpy(&s.sin_port, P(p + 2), 2); memcpy(&s.sin_addr, P(p + 4), 4); } return s; }
static void out_(u32 p, u32 len, const struct sockaddr_in *s) { if (p) { memset(P(p), 0, 16); w16(p, 2); memcpy(P(p + 2), &s->sin_port, 2); memcpy(P(p + 4), &s->sin_addr, 4); if (len) w32(len, 16); } }
#define SOCK(NUM, N) NAMED(ws##NUM, "ws2_32", "#" #NUM, N)
SOCK(1, 3) { struct sockaddr_in s; socklen_t l = sizeof s; int r; UNLOCKED(r = accept(FD(a[0]), (void *)&s, &l)); if (r < 0) return sres(r); int on = 1; setsockopt(r, SOL_SOCKET, SO_NOSIGPIPE, &on, 4); out_(a[1], a[2], &s); return r + 0x1000; }
SOCK(2, 3) { struct sockaddr_in s = in_(a[1]); return sres(bind(FD(a[0]), (void *)&s, sizeof s)); }
SOCK(3, 1) { return sres(close(FD(a[0]))); }
SOCK(4, 3) { struct sockaddr_in s = in_(a[1]); int r; UNLOCKED(r = connect(FD(a[0]), (void *)&s, sizeof s)); return sres(r); }
SOCK(5, 3) { struct sockaddr_in s; socklen_t l = sizeof s; int r = getpeername(FD(a[0]), (void *)&s, &l); if (!r) out_(a[1], a[2], &s); return sres(r); }
SOCK(6, 3) { struct sockaddr_in s; socklen_t l = sizeof s; int r = getsockname(FD(a[0]), (void *)&s, &l); if (!r) out_(a[1], a[2], &s); return sres(r); }
static bool opt_(u32 lv, u32 o, int *l, int *k) {
    if (lv == 6) { *l = IPPROTO_TCP; *k = TCP_NODELAY; return o == 1; }
    if (lv != 0xffff) return false;
    *l = SOL_SOCKET;
    switch (o) { case 4: *k = SO_REUSEADDR; return true; case 8: *k = SO_KEEPALIVE; return true; case 0x20: *k = SO_BROADCAST; return true; case 0x80: *k = SO_LINGER; return true; case 0x1001: *k = SO_SNDBUF; return true; case 0x1002: *k = SO_RCVBUF; return true; case 0x1007: *k = SO_ERROR; return true; case 0x1008: *k = SO_TYPE; return true; }
    return false;
}
SOCK(7, 5) { int l, k, v = 0; socklen_t n = 4; if (!opt_(a[1], a[2], &l, &k)) { werr = 10042; return INVALID; } int r = getsockopt(FD(a[0]), l, k, &v, &n); if (r) return sres(r); if (k == SO_ERROR && v) v = wsa(v); w32(a[3], v); w32(a[4], 4); return 0; }
SOCK(21, 5) { int l, k; if (!opt_(a[1], a[2], &l, &k)) return 0; int v = a[4] >= 4 ? r32(a[3]) : M[a[3]]; if (k == SO_LINGER) return 0; setsockopt(FD(a[0]), l, k, &v, 4); return 0; }
SOCK(8, 1) { return htonl(a[0]); }
SOCK(14, 1) { return ntohl(a[0]); }
SOCK(9, 1) { return htons(a[0]); }
SOCK(15, 1) { return ntohs(a[0]); }
SOCK(10, 3) { if (a[1] == 0x8004667e) { int v = r32(a[2]); return sres(ioctl(FD(a[0]), FIONBIO, &v)); } if (a[1] == 0x4004667f) { int v = 0; int r = ioctl(FD(a[0]), FIONREAD, &v); w32(a[2], v); return sres(r); } return 0; }
SOCK(11, 1) { return inet_addr(S(a[0])); }
SOCK(12, 1) { static u32 b; if (!b) b = galloc(32); struct in_addr i = {a[0]}; strcpy(S(b), inet_ntoa(i)); return b; }
SOCK(13, 2) { return sres(listen(FD(a[0]), a[1] > 128 ? 128 : a[1])); }
static int fl_(u32 f) { return (f & 1 ? MSG_OOB : 0) | (f & 2 ? MSG_PEEK : 0); }
SOCK(16, 4) { ssize_t r; UNLOCKED(r = recv(FD(a[0]), P(a[1]), a[2], fl_(a[3]))); return sres(r); }
SOCK(17, 6) { struct sockaddr_in s; socklen_t l = sizeof s; ssize_t r; UNLOCKED(r = recvfrom(FD(a[0]), P(a[1]), a[2], fl_(a[3]), (void *)&s, &l)); if (r >= 0) out_(a[4], a[5], &s); return sres(r); }
SOCK(18, 5) {                                                // select. fd_set: count, sockets
    fd_set f[3]; int hi = -1;
    for (int k = 0; k < 3; k++) { FD_ZERO(&f[k]); if (a[k + 1]) for (u32 j = 0; j < r32(a[k + 1]); j++) { int d = FD(r32(a[k + 1] + 4 + 4 * j)); if (d < 0 || d >= FD_SETSIZE) { werr = 10038; return INVALID; } FD_SET(d, &f[k]); if (d > hi) hi = d; } }
    struct timeval t; if (a[4]) { t.tv_sec = r32(a[4]); t.tv_usec = r32(a[4] + 4); }
    int r; UNLOCKED(r = select(hi + 1, &f[0], &f[1], &f[2], a[4] ? &t : NULL));
    if (r < 0) return sres(r);
    for (int k = 0; k < 3; k++) if (a[k + 1]) { u32 s = a[k + 1], n = 0; for (u32 j = 0; j < r32(s); j++) { u32 v = r32(s + 4 + 4 * j); if (FD_ISSET(FD(v), &f[k])) w32(s + 4 + 4 * n++, v); } w32(s, n); }
    return r;
}
SOCK(19, 4) { ssize_t r; UNLOCKED(r = send(FD(a[0]), P(a[1]), a[2], fl_(a[3]))); return sres(r); }
SOCK(20, 6) { struct sockaddr_in s = in_(a[4]); ssize_t r; UNLOCKED(r = sendto(FD(a[0]), P(a[1]), a[2], fl_(a[3]), (void *)&s, sizeof s)); return sres(r); }
SOCK(22, 2) { return sres(shutdown(FD(a[0]), a[1])); }
static u32 sock_(u32 af, u32 type) { if (af != 2) { werr = 10047; return INVALID; } int r = socket(AF_INET, type == 2 ? SOCK_DGRAM : SOCK_STREAM, 0); if (r < 0) return sres(r); int on = 1; setsockopt(r, SOL_SOCKET, SO_NOSIGPIPE, &on, 4); return r + 0x1000; }
SOCK(51, 3) { werr = 11004; return 0; }                     // gethostbyaddr, getprotobyname, getservbyname, getservbyport: only a mod's scripts could ask
SOCK(53, 1) { werr = 11004; return 0; }
SOCK(55, 2) { werr = 11004; return 0; }
SOCK(56, 2) { werr = 11004; return 0; }
SOCK(23, 3) { return sock_(a[0], a[1]); }
API(ws2_32, WSASocketA, 6) { return sock_(a[0], a[1]); }
API(ws2_32, WSAIoctl, 9) { werr = 10022; return INVALID; }
static u32 hostent;
static u32 host_(const char *n) {
    struct addrinfo h = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *r = NULL; int e; char nm[256]; snprintf(nm, sizeof nm, "%s", n);
    UNLOCKED(e = getaddrinfo(nm, NULL, &h, &r));
    if (e || !r) { werr = 11001; return 0; }
    if (!hostent) hostent = galloc(512);
    u32 p = hostent, k = 0; strcpy(S(p + 256), nm);
    w32(p, p + 256); w32(p + 4, p + 60); w16(p + 8, 2); w16(p + 10, 4); w32(p + 12, p + 16); w32(p + 60, 0);
    for (struct addrinfo *i = r; i && k < 8; i = i->ai_next, k++) { memcpy(P(p + 64 + 4 * k), &((struct sockaddr_in *)i->ai_addr)->sin_addr, 4); w32(p + 16 + 4 * k, p + 64 + 4 * k); }
    w32(p + 16 + 4 * k, 0); freeaddrinfo(r); return p;
}
SOCK(52, 1) { return host_(S(a[0])); }
SOCK(57, 2) { return sres(gethostname(S(a[0]), a[1])); }
SOCK(111, 0) { return werr; }
SOCK(112, 1) { werr = a[0]; return 0; }
SOCK(115, 2) { u32 p = a[1]; memset(P(p), 0, 398); w16(p, a[0]); w16(p + 2, 0x202); strcpy(S(p + 4), "WinSock 2.0"); w16(p + 390, 0x7fff); w16(p + 392, 65467); return 0; }
SOCK(116, 0) { return 0; }
SOCK(151, 2) { for (u32 j = 0; j < r32(a[1]); j++) if (r32(a[1] + 4 + 4 * j) == a[0]) return 1; return 0; }

// ---------------------------------------------------------------- numbers in text, as oleaut32 parses them
// NUMPARSE: +0 digits, +4 allowed, +8 seen, +12 characters used, +16 base shift, +20 power of ten
NAMED(oleaut32_o46, "oleaut32", "#46", 5) {                  // VarParseNumFromStr: text, locale, flags, NUMPARSE, digits
    const u16 *s = P(a[0]); u32 np = a[3], in = r32(np + 4), max = r32(np), out = 0; u8 *dig = P(a[4]); int k = 0, n = 0, pw = 0; bool any = false, dot = false;
    while ((in & 1) && (s[k] == ' ' || (s[k] >= 9 && s[k] <= 13))) k++, out |= 1;
    if (s[k] == '-' && in & 0x10) out |= 0x10010, k++; else if (s[k] == '+' && in & 4) out |= 4, k++;
    if (s[k] == '0' && (s[k + 1] | 32) == 'x' && in & 0x40) {
        for (k += 2;; k++) { int v = s[k] >= '0' && s[k] <= '9' ? s[k] - '0' : (s[k] | 32) >= 'a' && (s[k] | 32) <= 'f' ? (s[k] | 32) - 'a' + 10 : -1; if (v < 0) break; any = true; if ((n || v) && (u32)n < max) dig[n++] = v; }
        w32(np + 16, 4); out |= 0x40; w32(np, n); w32(np + 20, 0); w32(np + 8, out); w32(np + 12, k); return any ? 0 : 0x80020005;
    }
    for (;; k++) {
        if (s[k] >= '0' && s[k] <= '9') { any = true; int v = s[k] - '0'; if (!n && !v) { if (dot) pw--; continue; } if ((u32)n < max) { dig[n++] = v; if (dot) pw--; } else { if (v) out |= 0x20000; if (!dot) pw++; } }
        else if (s[k] == '.' && in & 0x100 && !dot) dot = true, out |= 0x100;
        else if (s[k] == ',' && in & 0x200 && any && !dot) out |= 0x200;
        else break;
    }
    if (!any) return 0x80020005;
    if ((s[k] | 32) == 'e' && in & 0x800) { int j = k + 1, sg = 1, e = 0; if (s[j] == '-') sg = -1, j++; else if (s[j] == '+') j++; if (s[j] >= '0' && s[j] <= '9') { for (; s[j] >= '0' && s[j] <= '9'; j++) if (e < 10000) e = e * 10 + s[j] - '0'; pw += sg * e; k = j; out |= 0x800; } }
    while (n && !dig[n - 1]) n--, pw++;
    while ((in & 2) && (s[k] == ' ' || (s[k] >= 9 && s[k] <= 13))) k++, out |= 2;
    if (in & 0x1000 && s[k]) return 0x80020005;
    if (!n) pw = 0;
    w32(np, n); w32(np + 8, out); w32(np + 12, k); w32(np + 16, 0); w32(np + 20, pw); return 0;
}
NAMED(oleaut32_o47, "oleaut32", "#47", 4) {                  // VarNumFromParseNum: NUMPARSE, digits, wanted types (bits), VARIANT
    u32 np = a[0], want = a[2], v = a[3]; const u8 *d = P(a[1]); int n = r32(np), pw = r32(np + 20), sh = r32(np + 16); bool neg = r32(np + 8) & 0x10000;
    double x = 0; char t[128]; int k = 0;
    if (sh) for (int j = 0; j < n; j++) x = x * (1 << sh) + d[j];
    else { for (int j = 0; j < n && j < 100; j++) t[k++] = '0' + d[j]; if (!k) t[k++] = '0'; snprintf(t + k, 16, "e%d", pw + (n > 100 ? n - 100 : 0)); x = strtod(t, NULL); }
    if (neg) x = -x;
    memset(P(v), 0, 16);
    bool whole = x == floor(x);
    static const struct { u8 t; double lo, hi; } it[] = {{16, -128, 127}, {17, 0, 255}, {2, -32768, 32767}, {18, 0, 65535}, {3, -2147483648.0, 2147483647}, {19, 0, 4294967295.0}, {20, -9.2e18, 9.2e18}};
    if (whole) for (int j = 0; j < 7; j++) if (want >> it[j].t & 1 && x >= it[j].lo && x <= it[j].hi) { w16(v, it[j].t); w64(v + 8, (u64)(i64)x); return 0; }
    if (want & 1 << 5) { w16(v, 5); memcpy(P(v + 8), &x, 8); return 0; }
    if (want & 1 << 4) { w16(v, 4); wf(v + 8, x); return 0; }
    for (int j = 4; j >= 0; j--) if (want >> it[j].t & 1 && rint(x) >= it[j].lo && rint(x) <= it[j].hi) { w16(v, it[j].t); w64(v + 8, (u64)(i64)rint(x)); return 0; }
    return 0x8002000a;
}
