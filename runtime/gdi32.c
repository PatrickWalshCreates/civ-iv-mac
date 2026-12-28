// SPDX-License-Identifier: GPL-3.0-or-later
// gdi32: drawing into the program's bitmaps. Text comes from CoreText.
#include "gdi.h"
#include <CoreText/CoreText.h>

typedef enum { O_NONE, O_DC, O_BMP, O_FONT, O_BRUSH, O_PEN, O_RGN } OType;
typedef struct Font {
    int height, width, weight; bool italic, under; char face[64];
    CTFontRef ct; float em, scale; int asc, desc, intl, extl, avg, maxw;
    struct Glyph { bool have; u16 g; int a, b, c, adv; int top, gw, gh; u8 *px; } g[256];
} Font;
typedef struct Dc { u32 bmp, font, brush, pen; u32 color, bk; bool opaque; int align, extra, ox, oy, mode; Region clip; bool clipped; bool window; int ww, wh; int px, py; } Dc;
typedef struct Obj { OType t; void *p; } Obj;
static Obj *os_; static u32 no, co, freeo[4096]; static int nf;
static u32 add(OType t, void *p) {
    u32 k = nf ? freeo[--nf] : no++;
    if (k >= co) os_ = realloc(os_, (co = co ? co * 2 : 1024) * sizeof *os_);
    os_[k] = (Obj){t, p}; return 0x30000 + 4 * k;
}
static void *get(u32 h, OType t) { u32 k = (h - 0x30000) / 4; return h >= 0x30000 && k < no && os_[k].t == t ? os_[k].p : NULL; }
Bitmap *gdi_bitmap(u32 h) { return get(h, O_BMP); }
Region *region(u32 h) { return get(h, O_RGN); }
static u32 stock[24];
API(gdi32, GetStockObject, 1);
static u32 brush_new(u32 color) { u32 *b = malloc(4); *b = color; return add(O_BRUSH, b); }
void gdi_delete(u32 h) {
    u32 k = (h - 0x30000) / 4; if (h < 0x30000 || k >= no) return;
    for (int j = 0; j < 24; j++) if (stock[j] == h) return;
    Obj *o = &os_[k];
    if (o->t == O_BMP) { Bitmap *b = o->p; if (b->own) gfree(b->bits); }
    if (o->t == O_FONT) { Font *f = o->p; for (int j = 0; j < 256; j++) free(f->g[j].px); if (f->ct) CFRelease(f->ct); }
    if (o->t == O_RGN) free(((Region *)o->p)->r);
    if (o->t == O_DC) free(((Dc *)o->p)->clip.r);
    if (o->t != O_NONE) { free(o->p); o->t = O_NONE; if (nf < 4096) freeo[nf++] = k; }
}
API(gdi32, DeleteObject, 1) { gdi_delete(a[0]); return 1; }
API(gdi32, DeleteDC, 1) { gdi_delete(a[0]); return 1; }
static u32 dc_new(void) { Dc *d = calloc(1, sizeof *d); d->bk = 0xffffff; d->opaque = true; u32 v; v = 13; d->font = gdi32_GetStockObject(NULL, &v); v = 0; d->brush = gdi32_GetStockObject(NULL, &v); v = 7; d->pen = gdi32_GetStockObject(NULL, &v); return add(O_DC, d); }
API(gdi32, CreateCompatibleDC, 1) { return dc_new(); }
API(gdi32, CreateDCA, 4) { u32 h = dc_new(); ((Dc *)get(h, O_DC))->window = true; return h; }
u32 gdi_window_dc(int w, int h) { u32 k = dc_new(); Dc *d = get(k, O_DC); d->window = true; d->ww = w; d->wh = h; return k; }

// ---------------------------------------------------------------- bitmaps
static u32 bmp_new(int w, int h, int bpp, u32 bits, bool down) {
    Bitmap *b = calloc(1, sizeof *b);
    b->w = w; b->h = h; b->bpp = bpp; b->down = down; b->stride = (w * bpp + 31) / 32 * 4;
    if (bpp == 16) { b->rm = 0x7c00; b->gm = 0x3e0; b->bm = 0x1f; }
    b->own = !bits; b->bits = bits ? bits : galloc(b->stride * h + 16);
    b->pal[1] = 0xffffff;
    return add(O_BMP, b);
}
static u8 *px(Bitmap *b, int x, int y) { return M + b->bits + b->stride * (b->down ? y : b->h - 1 - y) + x * b->bpp / 8; }
static int field(u32 v, u32 m) { if (!m) return 0; int s = __builtin_ctz(m); u32 x = m >> s; return ((v & m) >> s) * 255 / x; }
u32 gdi_get(Bitmap *b, int x, int y) {
    if (x < 0 || y < 0 || x >= b->w || y >= b->h) return 0;
    u8 *p = px(b, x, y);
    switch (b->bpp) { case 32: return *(u32 *)p; case 24: return p[0] | p[1] << 8 | p[2] << 16; case 16: { u32 v = *(u16 *)p; return field(v, b->rm) << 16 | field(v, b->gm) << 8 | field(v, b->bm); } case 8: return b->pal[*p]; case 4: return b->pal[*p >> (x & 1 ? 0 : 4) & 15]; case 1: return b->pal[*p >> (7 - (x & 7)) & 1]; }
    return 0;
}
static u8 nearest(Bitmap *b, u32 v, int n) { int best = 0, bd = 1 << 30; for (int k = 0; k < n; k++) { int r = (int)(b->pal[k] >> 16 & 255) - (int)(v >> 16 & 255), g = (int)(b->pal[k] >> 8 & 255) - (int)(v >> 8 & 255), l = (int)(b->pal[k] & 255) - (int)(v & 255), d = r * r + g * g + l * l; if (d < bd) { bd = d; best = k; } } return best; }
static void set(Bitmap *b, int x, int y, u32 v) {
    if (x < 0 || y < 0 || x >= b->w || y >= b->h) return;
    u8 *p = px(b, x, y);
    switch (b->bpp) {
    case 32: *(u32 *)p = v; break; case 24: p[0] = v; p[1] = v >> 8; p[2] = v >> 16; break;
    case 16: { u32 o = 0; u32 m[3] = {b->rm, b->gm, b->bm}; for (int k = 0; k < 3; k++) if (m[k]) { int s = __builtin_ctz(m[k]); o |= ((v >> (16 - 8 * k) & 255) * (m[k] >> s) + 127) / 255 << s; } *(u16 *)p = o; break; }
    case 8: *p = nearest(b, v, 256); break;
    case 1: { int bit = 7 - (x & 7); u32 g = (v & 255) + (v >> 8 & 255) + (v >> 16 & 255); *p = (*p & ~(1 << bit)) | (g > 382) << bit; break; }
    }
}
u32 gdi_new_bitmap(int w, int h, int bpp, const u8 *rgba) { u32 k = bmp_new(w, h, bpp, 0, true); Bitmap *b = get(k, O_BMP); if (rgba) for (int y = 0; y < h; y++) for (int x = 0; x < w; x++, rgba += 4) set(b, x, y, rgba[3] << 24 | rgba[0] << 16 | rgba[1] << 8 | rgba[2]); return k; }
API(gdi32, CreateCompatibleBitmap, 3) { return bmp_new(a[1], a[2], 32, 0, true); }
API(gdi32, CreateBitmap, 5) { u32 k = bmp_new(a[0], a[1], a[3], 0, true); if (a[4]) { Bitmap *b = get(k, O_BMP); int st = (b->w * b->bpp + 15) / 16 * 2; for (int y = 0; y < b->h; y++) memcpy(M + b->bits + b->stride * y, M + a[4] + st * y, st); } return k; }
static u32 dib(const u8 *d, u32 bits) {
    int w = *(i32 *)(d + 4), h = *(i32 *)(d + 8), bpp = *(u16 *)(d + 14); u32 comp = *(u32 *)(d + 16), used = *(u32 *)(d + 32);
    u32 k = bmp_new(w, abs(h), bpp, bits, h < 0); Bitmap *b = get(k, O_BMP); const u32 *pal = (u32 *)(d + *(u32 *)d);
    if (comp == 3 && bpp == 16) { b->rm = pal[0]; b->gm = pal[1]; b->bm = pal[2]; }
    if (bpp <= 8) for (u32 j = 0; j < (used ? used : 1u << bpp) && j < 256; j++) b->pal[j] = pal[j] & 0xffffff;
    return k;
}
u32 gdi_from_dib(const u8 *d, const u8 *bits) { u32 k = dib(d, 0); Bitmap *b = get(k, O_BMP); memcpy(M + b->bits, bits, b->stride * b->h); return k; }
API(gdi32, CreateDIBSection, 6) { u32 k = dib(P(a[1]), 0); if (a[3]) w32(a[3], ((Bitmap *)get(k, O_BMP))->bits); return k; }
API(gdi32, GetDIBits, 7) {                                   // dc, bmp, start, lines, bits, info, usage
    Bitmap *b = get(a[1], O_BMP); if (!b) return 0; u32 p = a[5];
    if (!r16(p + 14)) { w32(p + 4, b->w); w32(p + 8, b->h); w16(p + 12, 1); w16(p + 14, b->bpp); w32(p + 16, b->bpp == 16 ? 3 : 0); w32(p + 20, b->stride * b->h); if (b->bpp == 16) { w32(p + 40, b->rm); w32(p + 44, b->gm); w32(p + 48, b->bm); } return b->h; }
    if (!a[4]) return b->h;
    int st = (b->w * r16(p + 14) + 31) / 32 * 4; bool down = (i32)r32(p + 8) < 0;
    for (u32 y = 0; y < a[3]; y++) for (int x = 0; x < b->w; x++) { u32 v = gdi_get(b, x, down ? y + a[2] : b->h - 1 - (y + a[2])); u32 o = a[4] + st * y; if (r16(p + 14) == 32) w32(o + 4 * x, v); else if (r16(p + 14) == 24) { M[o + 3 * x] = v; M[o + 3 * x + 1] = v >> 8; M[o + 3 * x + 2] = v >> 16; } }
    return a[3];
}
API(gdi32, GetObjectA, 3) {
    Bitmap *b = get(a[0], O_BMP); Font *f = get(a[0], O_FONT); u32 p = a[2];
    if (b) { if (!p) return 24; memset(P(p), 0, a[1]); w32(p + 4, b->w); w32(p + 8, b->h); w32(p + 12, b->stride); w16(p + 16, 1); w16(p + 18, b->bpp); w32(p + 20, b->bits); if (a[1] >= 84) { w32(p + 24, 40); w32(p + 28, b->w); w32(p + 32, b->h); w16(p + 36, 1); w16(p + 38, b->bpp); w32(p + 44, b->stride * b->h); return 84; } return 24; }
    if (f) { if (!p) return 60; memset(P(p), 0, a[1]); w32(p, f->height); w32(p + 16, f->weight); M[p + 20] = f->italic; put_a(f->face, S(p + 28), 32); return 60; }
    return 0;
}
API(gdi32, GetObjectW, 3) { Font *f = get(a[0], O_FONT); if (!f) return gdi32_GetObjectA(c, a); u32 p = a[2]; if (!p) return 92; memset(P(p), 0, a[1]); w32(p, f->height); w32(p + 16, f->weight); M[p + 20] = f->italic; put_w(f->face, P(p + 28), 32); return 92; }

// ---------------------------------------------------------------- fonts
static u32 be16(const u8 *p) { return p[0] << 8 | p[1]; }
static void load(Font *f) {
    if (f->ct) return;
    f->ct = mac_font(f->face, 100, f->weight, f->italic);
    double wa = CTFontGetAscent(f->ct) / 100, wd = CTFontGetDescent(f->ct) / 100, upm = CTFontGetUnitsPerEm(f->ct), el = 0, av = 0.45;
    CFDataRef t = CTFontCopyTable(f->ct, kCTFontTableOS2, 0);
    if (t) { const u8 *p = CFDataGetBytePtr(t); if (CFDataGetLength(t) >= 78 && be16(p + 74)) { wa = be16(p + 74) / upm; wd = be16(p + 76) / upm; av = (int16_t)be16(p + 2) / upm; } CFRelease(t); }
    t = CTFontCopyTable(f->ct, kCTFontTableHhea, 0);
    if (t) { const u8 *p = CFDataGetBytePtr(t); double h = ((int16_t)be16(p + 4) - (int16_t)be16(p + 6) + (int16_t)be16(p + 8)) / upm; el = fmax(0, h - wa - wd); CFRelease(t); }
    double em = f->height < 0 ? -f->height : f->height > 0 ? f->height / (wa + wd) : 12;
    if (em < 1) em = 1;
    CTFontRef b = CTFontCreateCopyWithAttributes(f->ct, em, NULL, NULL); CFRelease(f->ct); f->ct = b;
    f->em = em; f->asc = (int)lround(wa * em); f->desc = (int)lround(wd * em); if (f->height > 0) f->desc = f->height - f->asc;
    f->intl = f->asc + f->desc - (int)lround(em); if (f->intl < 0) f->intl = 0; f->extl = (int)lround(el * em); f->avg = (int)lround(av * em); if (f->avg < 1) f->avg = 1;
    CGRect r = CTFontGetBoundingBox(b); f->maxw = (int)ceil(r.size.width);
}
static struct Glyph *glyph(Font *f, u8 ch, bool draw) {
    struct Glyph *g = &f->g[ch];
    if (!g->have) {
        load(f); g->have = true; UniChar u = cp_to_u16(ch); CGGlyph n = 0; CTFontGetGlyphsForCharacters(f->ct, &u, &n, 1); CTFontRef use = f->ct;
        (void)use; g->g = n; CGSize ad; CGRect r = CTFontGetBoundingRectsForGlyphs(f->ct, kCTFontOrientationHorizontal, &n, NULL, 1); CTFontGetAdvancesForGlyphs(f->ct, kCTFontOrientationHorizontal, &n, &ad, 1);
        g->adv = (int)lround(ad.width); if (r.size.width <= 0) { g->a = 0; g->b = g->adv; g->c = 0; }
        else { int l = (int)floor(r.origin.x), e = (int)ceil(r.origin.x + r.size.width); g->a = l; g->b = e - l; g->c = g->adv - e; int t = (int)ceil(r.origin.y + r.size.height), b = (int)floor(r.origin.y); g->top = t; g->gw = e - l; g->gh = t - b; }
    }
    if (draw && !g->px && g->gw > 0 && g->gh > 0) {
        g->px = calloc(g->gw, g->gh); CGColorSpaceRef cs = CGColorSpaceCreateDeviceGray(); CGContextRef x = CGBitmapContextCreate(g->px, g->gw, g->gh, 8, g->gw, cs, kCGImageAlphaNone);
        CGContextSetShouldSmoothFonts(x, false); CGContextSetGrayFillColor(x, 1, 1); CGPoint p = {-g->a, g->gh - g->top}; CGGlyph n = g->g; CTFontDrawGlyphs(f->ct, &n, &p, 1, x); CGContextRelease(x); CGColorSpaceRelease(cs);
    }
    return g;
}
static u32 font_new(u32 p, const char *face) { Font *f = calloc(1, sizeof *f); f->height = r32(p); f->width = r32(p + 4); f->weight = r32(p + 16); f->italic = M[p + 20]; f->under = M[p + 21]; snprintf(f->face, 64, "%s", face); if (env("CIV_FONTS")) logf_("[font] \"%s\" %d weight %d", face, f->height, f->weight); return add(O_FONT, f); }
API(gdi32, CreateFontIndirectA, 1) { char t[64]; return font_new(a[0], utf8_a(S(a[0] + 28), t, 64)); }
API(gdi32, CreateFontIndirectW, 1) { char t[64]; return font_new(a[0], utf8_w(P(a[0] + 28), t, 64)); }
static u32 gdi32_GetStockObject(Ctx *c, u32 *a) {
    u32 k = a[0]; if (k >= 24) return 0; if (stock[k]) return stock[k];
    static const u32 col[] = {0xffffff, 0xc0c0c0, 0x808080, 0x404040, 0, 0xffffffff};
    if (k <= 5) return stock[k] = brush_new(col[k]);
    if (k <= 8) { u32 *b = malloc(4); *b = k == 6 ? 0xffffff : k == 7 ? 0 : 0xffffffff; return stock[k] = add(O_PEN, b); }
    if (k == 15) return stock[k] = 0x2ffff;
    if (k == 18) return stock[k] = brush_new(0xffffff);
    Font *f = calloc(1, sizeof *f); f->height = k == 17 ? -11 : 16; f->weight = 400; strcpy(f->face, k == 10 || k == 11 ? "Courier New" : "Tahoma"); return stock[k] = add(O_FONT, f);
}
API(gdi32, CreateSolidBrush, 1) { return brush_new(a[0]); }
API(gdi32, CreatePen, 3) { u32 *b = malloc(4); *b = a[2]; return add(O_PEN, b); }
API(gdi32, SelectObject, 2) {
    Dc *d = get(a[0], O_DC); u32 k = (a[1] - 0x30000) / 4; if (!d || a[1] < 0x30000 || k >= no) return 0; u32 *s = NULL;
    switch (os_[k].t) { case O_BMP: s = &d->bmp; break; case O_FONT: s = &d->font; break; case O_BRUSH: s = &d->brush; break; case O_PEN: s = &d->pen; break; case O_RGN: { Region *r = os_[k].p; free(d->clip.r); d->clip = *r; d->clip.cap = r->n; d->clip.r = malloc(r->n * 16 + 16); memcpy(d->clip.r, r->r, r->n * 16); d->clipped = true; return 2; } default: return 0; }
    u32 o = *s; *s = a[1]; if (!o && s == &d->bmp) { static u32 one; if (!one) one = bmp_new(1, 1, 1, 0, true); o = one; } return o;
}
API(gdi32, GetCurrentObject, 2) { Dc *d = get(a[0], O_DC); if (!d) return 0; return a[1] == 1 ? d->pen : a[1] == 2 ? d->brush : a[1] == 6 ? d->font : a[1] == 7 ? d->bmp : 0; }
API(gdi32, SetTextColor, 2) { Dc *d = get(a[0], O_DC); if (!d) return INVALID; u32 o = d->color; d->color = a[1]; return o; }
API(gdi32, SetBkColor, 2) { Dc *d = get(a[0], O_DC); if (!d) return INVALID; u32 o = d->bk; d->bk = a[1]; return o; }
API(gdi32, SetBkMode, 2) { Dc *d = get(a[0], O_DC); if (!d) return 0; u32 o = d->opaque ? 2 : 1; d->opaque = a[1] == 2; return o; }
API(gdi32, SetTextAlign, 2) { Dc *d = get(a[0], O_DC); if (!d) return 0; u32 o = d->align; d->align = a[1]; return o; }
API(gdi32, SetTextCharacterExtra, 2) { Dc *d = get(a[0], O_DC); if (!d) return 0; u32 o = d->extra; d->extra = a[1]; return o; }
API(gdi32, SetMapMode, 2) { return 1; }
API(gdi32, SetStretchBltMode, 2) { return 1; }
API(gdi32, GdiFlush, 0) { return 1; }
API(gdi32, MoveToEx, 4) { Dc *d = get(a[0], O_DC); if (d) { d->px = a[1]; d->py = a[2]; } return 1; }
API(gdi32, SetViewportOrgEx, 4) { Dc *d = get(a[0], O_DC); if (!d) return 0; if (a[3]) { w32(a[3], d->ox); w32(a[3] + 4, d->oy); } d->ox = a[1]; d->oy = a[2]; return 1; }
API(gdi32, OffsetViewportOrgEx, 4) { Dc *d = get(a[0], O_DC); if (!d) return 0; if (a[3]) { w32(a[3], d->ox); w32(a[3] + 4, d->oy); } d->ox += a[1]; d->oy += a[2]; return 1; }
API(gdi32, GetDeviceCaps, 2) { int w, h; mac_screen(&w, &h); switch (a[1]) { case 2: return 1; case 4: return 320; case 6: return 240; case 8: return w; case 10: return h; case 12: return 32; case 14: return 1; case 24: return INVALID; case 38: return 0x7e99; case 88: case 90: return 96; case 116: return 60; case 117: return h; case 118: return w; } return 0; }
static void metrics(Font *f, i32 *m) { load(f); int v[11] = {f->asc + f->desc, f->asc, f->desc, f->intl, f->extl, f->avg, f->maxw, f->weight ? f->weight : 400, 0, 96, 96}; memcpy(m, v, 44); }
static Font *dcfont(u32 h) { Dc *d = get(h, O_DC); return d ? get(d->font, O_FONT) : NULL; }
API(gdi32, GetTextMetricsA, 2) { Font *f = dcfont(a[0]); if (!f) return 0; u32 p = a[1]; metrics(f, P(p)); M[p + 44] = 30; M[p + 45] = 255; M[p + 46] = 31; M[p + 47] = 32; M[p + 48] = f->italic; M[p + 49] = 0; M[p + 50] = 0; M[p + 51] = 0x27; M[p + 52] = 0; return 1; }
API(gdi32, GetTextMetricsW, 2) { Font *f = dcfont(a[0]); if (!f) return 0; u32 p = a[1]; metrics(f, P(p)); w16(p + 44, 30); w16(p + 46, 0xffff); w16(p + 48, 31); w16(p + 50, 32); M[p + 52] = f->italic; M[p + 53] = 0; M[p + 54] = 0; M[p + 55] = 0x27; M[p + 56] = 0; return 1; }
static u32 otm(u32 dc, u32 n, u32 p, bool wide) {
    Font *f = dcfont(dc); if (!f) return 0; u32 base = wide ? 216 : 212, len = (u32)strlen(f->face) + 1, z = wide ? 2 : 1, all = base + 4 * len * z + 32;
    if (!p) return all; if (n < base) return 0; memset(P(p), 0, n < all ? n : all); u32 v[2] = {dc, p + 4}; if (wide) gdi32_GetTextMetricsW(NULL, v); else gdi32_GetTextMetricsA(NULL, v);
    w32(p, all); u32 q = p + 4 + (wide ? 60 : 56); q = (q + 1 + 10 + 3) & ~3u;            // after filler and panose
    w32(q, 0x40); w32(q + 4, 0); w32(q + 8, 1); w32(q + 12, 0); w32(q + 16, 0); w32(q + 20, 2048); w32(q + 24, f->asc - f->intl); w32(q + 28, -f->desc); w32(q + 32, f->extl); w32(q + 36, (u32)(f->em * 0.7f)); w32(q + 40, (u32)(f->em * 0.5f)); w32(q + 60, f->asc); w32(q + 64, -f->desc);
    if (n >= all) { u32 s = p + base; for (int k = 0; k < 4; k++) { w32(p + base - 16 + 4 * k, s - p); if (wide) put_w(k == 2 ? "Regular" : f->face, P(s), len + 8); else put_a(k == 2 ? "Regular" : f->face, S(s), len + 8); s += (k == 2 ? 8 : len) * z; } }
    return all;
}
API(gdi32, GetOutlineTextMetricsA, 3) { return otm(a[0], a[1], a[2], false); }
API(gdi32, GetOutlineTextMetricsW, 3) { return otm(a[0], a[1], a[2], true); }
static u32 abc(u32 dc, u32 lo, u32 hi, u32 p, bool wide) { Font *f = dcfont(dc); if (!f) return 0; for (u32 k = lo; k <= hi; k++, p += 12) { struct Glyph *g = glyph(f, wide ? u16_to_cp(k, NULL) : k, false); w32(p, g->a); w32(p + 4, g->b); w32(p + 8, g->c); } return 1; }
API(gdi32, GetCharABCWidthsA, 4) { return abc(a[0], a[1], a[2], a[3], false); }
API(gdi32, GetCharABCWidthsW, 4) { return abc(a[0], a[1], a[2], a[3], true); }
API(gdi32, GetCharWidth32A, 4) { Font *f = dcfont(a[0]); if (!f) return 0; for (u32 k = a[1]; k <= a[2]; k++) w32(a[3] + 4 * (k - a[1]), glyph(f, k, false)->adv); return 1; }
static int width(Dc *d, Font *f, const u8 *s, int n) { int w = 0; for (int k = 0; k < n; k++) w += glyph(f, s[k], false)->adv + d->extra; return w; }
API(gdi32, GetTextExtentPoint32A, 4) { Dc *d = get(a[0], O_DC); Font *f = dcfont(a[0]); if (!f) return 0; load(f); w32(a[3], width(d, f, P(a[1]) ?: M, a[2])); w32(a[3] + 4, f->asc + f->desc); return 1; }
static u32 enum_one(u32 fn, u32 lp, const char *face) {
    u32 lf = galloc(160), tm = galloc(100); w32(lf, 16); w32(lf + 16, 400); put_a(face, S(lf + 28), 32); put_a(face, S(lf + 60), 64); strcpy(S(lf + 124), "Regular"); w32(tm, 16); w32(tm + 4, 13); w32(tm + 8, 3); w32(tm + 20, 7); w32(tm + 28, 400); M[tm + 51] = 0x27;
    u32 r = guest_call(fn, 4, lf, tm, 4, lp); gfree(lf); gfree(tm); return r;
}
API(gdi32, EnumFontFamiliesExA, 5) { const char *n = S(a[1] + 28); if (*n) return enum_one(a[2], a[3], n); static const char *all[] = {"Arial", "Courier New", "Georgia", "Tahoma", "Times New Roman", "Verdana"}; u32 r = 1; for (int k = 0; k < 6 && r; k++) r = enum_one(a[2], a[3], all[k]); return r; }
API(gdi32, AddFontResourceA, 1) { char t[1024], h[1200]; host_path(utf8_a(S(a[0]), t, sizeof t), h, sizeof h); CFURLRef u = CFURLCreateFromFileSystemRepresentation(NULL, (u8 *)h, strlen(h), false); bool ok = CTFontManagerRegisterFontsForURL(u, kCTFontManagerScopeProcess, NULL); CFRelease(u); logf_("[font] add %s: %d", h, ok); return ok; }
API(gdi32, RemoveFontResourceA, 1) { return 1; }

// ---------------------------------------------------------------- drawing
static bool in_clip(Dc *d, int x, int y) { if (!d->clipped) return true; for (int k = 0; k < d->clip.n; k++) if (x >= d->clip.r[k].l && x < d->clip.r[k].r && y >= d->clip.r[k].t && y < d->clip.r[k].b) return true; return false; }
static u32 rgb(u32 c) { return (c & 255) << 16 | (c & 0xff00) | (c >> 16 & 255); }
static void box(Dc *d, Bitmap *b, int l, int t, int r, int e, u32 col) { for (int y = t < 0 ? 0 : t; y < e && y < b->h; y++) for (int x = l < 0 ? 0 : l; x < r && x < b->w; x++) if (in_clip(d, x, y)) set(b, x, y, col); }
void gdi_fill(u32 dc, const i32 *r, u32 brush) { Dc *d = get(dc, O_DC); u32 *k = get(brush, O_BRUSH); Bitmap *b = d ? get(d->bmp, O_BMP) : NULL; if (b && k && *k != 0xffffffff) box(d, b, r[0] + d->ox, r[1] + d->oy, r[2] + d->ox, r[3] + d->oy, rgb(*k)); }
static void text(Dc *d, int x, int y, const u8 *s, int n, const i32 *clip) {
    Font *f = get(d->font, O_FONT); Bitmap *b = get(d->bmp, O_BMP); if (!f || !b) return;
    load(f); int w = width(d, f, s, n), h = f->asc + f->desc;
    if (d->align & 1) { x = d->px; y = d->py; }
    if ((d->align & 6) == 6) x -= w / 2; else if (d->align & 2) x -= w;
    if ((d->align & 24) == 24) y -= f->asc; else if (d->align & 8) y -= h;
    x += d->ox; y += d->oy;
    if (d->opaque) box(d, b, x, y, x + w, y + h, rgb(d->bk));
    u32 cl = rgb(d->color); int cr = cl >> 16 & 255, cg = cl >> 8 & 255, cb = cl & 255;
    for (int k = 0; k < n; k++) {
        struct Glyph *g = glyph(f, s[k], true);
        if (g->px) for (int j = 0; j < g->gh; j++) for (int i = 0; i < g->gw; i++) {
            int v = g->px[j * g->gw + i], X = x + g->a + i, Y = y + f->asc - g->top + j; if (!v || X < 0 || Y < 0 || X >= b->w || Y >= b->h || !in_clip(d, X, Y)) continue;
            if (clip && (X < clip[0] + d->ox || Y < clip[1] + d->oy || X >= clip[2] + d->ox || Y >= clip[3] + d->oy)) continue;
            u32 o = gdi_get(b, X, Y); int r = o >> 16 & 255, gg = o >> 8 & 255, l = o & 255;
            set(b, X, Y, (r + (cr - r) * v / 255) << 16 | (gg + (cg - gg) * v / 255) << 8 | (l + (cb - l) * v / 255));
        }
        x += g->adv + d->extra;
    }
    if (d->align & 1) d->px += w;
}
API(gdi32, TextOutA, 5) { Dc *d = get(a[0], O_DC); if (d) text(d, a[1], a[2], P(a[3]) ?: M, a[4], NULL); return 1; }
static u8 *narrow(u32 p, u32 n) { u8 *s = malloc(n + 1); for (u32 k = 0; k < n; k++) s[k] = u16_to_cp(r16(p + 2 * k), NULL); return s; }
API(gdi32, TextOutW, 5) { Dc *d = get(a[0], O_DC); u8 *s = narrow(a[3], a[4]); if (d) text(d, a[1], a[2], s, a[4], NULL); free(s); return 1; }
API(gdi32, ExtTextOutA, 8) { Dc *d = get(a[0], O_DC); if (!d) return 0; Bitmap *b = get(d->bmp, O_BMP); const i32 *r = P(a[4]); if (b && r && a[3] & 2) box(d, b, r[0] + d->ox, r[1] + d->oy, r[2] + d->ox, r[3] + d->oy, rgb(d->bk)); if (a[6]) text(d, a[1], a[2], P(a[5]), a[6], a[3] & 4 ? r : NULL); return 1; }
API(gdi32, ExtTextOutW, 8) { u8 *s = narrow(a[5], a[6]); u32 g = galloc(a[6] + 1); memcpy(P(g), s, a[6]); free(s); u32 v[8]; memcpy(v, a, 32); v[5] = g; u32 r = gdi32_ExtTextOutA(c, v); gfree(g); return r; }
API(user32, DrawTextExA, 6) {                                // dc, text, n, rect, format, params
    Dc *d = get(a[0], O_DC); Font *f = dcfont(a[0]); if (!f) return 0; load(f);
    const u8 *s = P(a[1]); int n = (i32)a[2] < 0 ? (int)strlen((char *)s) : a[2]; i32 *r = P(a[3]); u32 fm = a[4]; int lh = f->asc + f->desc + (fm & 0x200 ? f->extl : 0), W = r[2] - r[0], y = r[1], mw = 0; bool one = fm & 0x20;
    struct { int s, n; } ln[256]; int nl = 0;
    for (int p = 0; p < n && nl < 256;) {
        int e = p, w = 0, sp = -1;
        while (e < n && (one || (s[e] != '\n' && s[e] != '\r'))) { int g = glyph(f, s[e], false)->adv + d->extra; if (fm & 0x10 && !one && w + g > W && e > p) { if (sp > p) e = sp; break; } if (s[e] == ' ') sp = e; w += g; e++; }
        ln[nl].s = p; ln[nl++].n = e - p; if (e < n && s[e] == '\r') e++; if (e < n && s[e] == '\n') e++; else if (e < n && s[e] == ' ') e++; p = e;
    }
    for (int k = 0; k < nl; k++) { int w = width(d, f, s + ln[k].s, ln[k].n); if (w > mw) mw = w; }
    if (one && fm & 4) y = r[1] + (r[3] - r[1] - lh) / 2; else if (one && fm & 8) y = r[3] - lh;
    if (fm & 0x400) { r[2] = r[0] + mw; r[3] = r[1] + nl * lh; return nl * lh; }
    int al = d->align; d->align = 0;
    for (int k = 0; k < nl; k++, y += lh) { int w = width(d, f, s + ln[k].s, ln[k].n), x = fm & 1 ? r[0] + (W - w) / 2 : fm & 2 ? r[2] - w : r[0]; text(d, x, y, s + ln[k].s, ln[k].n, fm & 0x100 ? NULL : r); }
    d->align = al; return nl * lh;
}
static void blit(Dc *d, int x, int y, int w, int h, Bitmap *s, int sx, int sy, int sw, int sh, u32 rop) {
    Bitmap *b = get(d->bmp, O_BMP); if (!b) return; x += d->ox; y += d->oy;
    if (rop == 0xcc0020 && s && w == sw && h == sh && s->bpp == b->bpp && b->bpp >= 24 && !d->clipped) {
        if (x < 0) { sx -= x; w += x; x = 0; } if (y < 0) { sy -= y; h += y; y = 0; } if (sx < 0) { x -= sx; w += sx; sx = 0; } if (sy < 0) { y -= sy; h += sy; sy = 0; }
        if (x + w > b->w) w = b->w - x; if (y + h > b->h) h = b->h - y; if (sx + w > s->w) w = s->w - sx; if (sy + h > s->h) h = s->h - sy; if (w <= 0) return;
        for (int j = 0; j < h; j++) memmove(px(b, x, y + j), px(s, sx, sy + j), w * b->bpp / 8); return;
    }
    u32 *br = get(d->brush, O_BRUSH), pat = br ? rgb(*br) : 0;
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
        if (!in_clip(d, x + i, y + j)) continue; int X = sw == w ? sx + i : sx + (int)((i64)i * sw / w), Y = sh == h ? sy + j : sy + (int)((i64)j * sh / h); u32 v = s ? gdi_get(s, X, Y) : 0, o;
        switch (rop) { case 0xcc0020: o = v; break; case 0x42: o = 0; break; case 0xff0062: o = 0xffffff; break; case 0xf00021: o = pat; break; case 0x8800c6: o = v & gdi_get(b, x + i, y + j); break; case 0xee0086: o = v | gdi_get(b, x + i, y + j); break; case 0x660046: o = v ^ gdi_get(b, x + i, y + j); break; case 0x330008: o = ~v; break; default: o = v; }
        set(b, x + i, y + j, o);
    }
}
API(gdi32, BitBlt, 9) { Dc *d = get(a[0], O_DC), *s = get(a[5], O_DC); if (!d) return 0; blit(d, a[1], a[2], a[3], a[4], s ? get(s->bmp, O_BMP) : NULL, a[6], a[7], a[3], a[4], a[8]); return 1; }
API(gdi32, StretchBlt, 11) { Dc *d = get(a[0], O_DC), *s = get(a[5], O_DC); if (!d) return 0; blit(d, a[1], a[2], a[3], a[4], s ? get(s->bmp, O_BMP) : NULL, a[6], a[7], a[8], a[9], a[10]); return 1; }
API(gdi32, PatBlt, 6) { Dc *d = get(a[0], O_DC); if (d) blit(d, a[1], a[2], a[3], a[4], NULL, 0, 0, a[3], a[4], a[5]); return 1; }
API(gdi32, SetDIBitsToDevice, 12) { Dc *d = get(a[0], O_DC); if (!d) return 0; u32 k = dib(P(a[10]), a[9]); Bitmap *b = get(k, O_BMP); b->own = false; int sy = b->down ? (int)a[6] : b->h - (int)a[6] - (int)a[4]; blit(d, a[1], a[2], a[3], a[4], b, a[5], sy, a[3], a[4], 0xcc0020); gdi_delete(k); return a[4]; }
API(gdi32, GetPixel, 3) { Dc *d = get(a[0], O_DC); Bitmap *b = d ? get(d->bmp, O_BMP) : NULL; return b ? rgb(gdi_get(b, a[1], a[2]) & 0xffffff) : INVALID; }
API(gdi32, SetPixel, 4) { Dc *d = get(a[0], O_DC); Bitmap *b = d ? get(d->bmp, O_BMP) : NULL; if (b) set(b, a[1], a[2], rgb(a[3])); return a[3]; }

// ---------------------------------------------------------------- regions
void region_rect(Region *g, int l, int t, int r, int b) { g->n = 0; if (r <= l || b <= t) return; if (!g->cap) { g->cap = 1; g->r = malloc(16); } g->n = 1; g->r[0].l = l; g->r[0].t = t; g->r[0].r = r; g->r[0].b = b; }
API(gdi32, CreateRectRgn, 4) { Region *g = calloc(1, sizeof *g); region_rect(g, a[0], a[1], a[2], a[3]); return add(O_RGN, g); }
API(gdi32, CreateRectRgnIndirect, 1) { return gdi32_CreateRectRgn(c, P(a[0])); }
API(gdi32, SetRectRgn, 5) { Region *g = region(a[0]); if (g) region_rect(g, a[1], a[2], a[3], a[4]); return 1; }
API(gdi32, ExtCreateRegion, 3) { u32 p = a[2]; Region *g = calloc(1, sizeof *g); g->n = g->cap = r32(p + 8); g->r = malloc(16 * g->n + 16); memcpy(g->r, P(p + r32(p)), 16 * g->n); return add(O_RGN, g); }
API(gdi32, GetRegionData, 3) { Region *g = region(a[0]); if (!g) return 0; u32 n = 32 + 16 * g->n, p = a[2]; if (!p) return n; if (a[1] < n) return 0; i32 b[4] = {0}; for (int k = 0; k < g->n; k++) { if (!k || g->r[k].l < b[0]) b[0] = g->r[k].l; if (!k || g->r[k].t < b[1]) b[1] = g->r[k].t; if (!k || g->r[k].r > b[2]) b[2] = g->r[k].r; if (!k || g->r[k].b > b[3]) b[3] = g->r[k].b; } w32(p, 32); w32(p + 4, 1); w32(p + 8, g->n); w32(p + 12, 16 * g->n); memcpy(P(p + 16), b, 16); memcpy(P(p + 32), g->r, 16 * g->n); return n; }
API(gdi32, SelectClipRgn, 2) { Dc *d = get(a[0], O_DC); if (!d) return 0; if (!a[1]) { d->clipped = false; return 2; } return gdi32_SelectObject(c, a); }
// what only D3DX's own fonts would ask for
API(gdi32, GetFontLanguageInfo, 1) { return 0; }
API(gdi32, TranslateCharsetInfo, 3) { w32(a[1], 0); w32(a[1] + 4, 1252); return 1; }
API(gdi32, GetGlyphOutlineA, 7) { return INVALID; }
API(gdi32, GetGlyphOutlineW, 7) { return INVALID; }
API(gdi32, GetCharacterPlacementA, 6) { return 0; }
API(gdi32, GetCharacterPlacementW, 6) { return 0; }
