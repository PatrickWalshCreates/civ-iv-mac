// SPDX-License-Identifier: GPL-3.0-or-later
// Direct3D 9 on Metal. Objects live in guest memory as {method table, references, number}; what they stand for lives here.
#include <unistd.h>
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include "gdi.h"
#include "shader.h"
#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>
extern "C" void mac_mode(int w, int h);
extern "C" void mac_picture(double *x, double *y, double *w, double *h);
using std::vector;
enum : u32 { OK = 0, INVALIDCALL = 0x8876086c, NOTAVAILABLE = 0x8876086a, NOINTERFACE = 0x80004002, NOTFOUND = 0x88760866 };
#define METHOD(NAME) static u32 NAME(Ctx *c, u32 *a)

// ---------------------------------------------------------------- objects
enum Kind { KD3D, KDEVICE, KTEXTURE, KCUBE, KVOLUME, KSURFACE, KVOLLEVEL, KVB, KIB, KDECL, KVS, KPS, KBLOCK, KQUERY, KSWAP, KINDS };
struct Object { Kind kind; u32 guest = 0; int refs = 1, binds = 0; std::map<std::string, vector<u8>> priv; virtual ~Object() {} };
static vector<Object *> objects(1); static vector<u32> spare;
static u32 vtables[KINDS];
static Object *obj_(u32 g) { if (!g) return nullptr; u32 k = r32(g + 8); return k < objects.size() ? objects[k] : nullptr; }
template <class T> static T *as(u32 g) { return static_cast<T *>(obj_(g)); }
static u32 publish(Object *o, Kind k) { o->kind = k; u32 n; if (spare.empty()) { n = (u32)objects.size(); objects.push_back(o); } else { n = spare.back(); spare.pop_back(); objects[n] = o; } o->guest = galloc(16); w32(o->guest, vtables[k]); w32(o->guest + 4, 1); w32(o->guest + 8, n); return o->guest; }
static void maybe_free(Object *o) { if (o->refs > 0 || o->binds > 0) return; if (o->guest) { u32 n = r32(o->guest + 8); objects[n] = nullptr; spare.push_back(n); gfree(o->guest); } delete o; }
static void hold(Object *o) { if (o) o->binds++; }
static void drop(Object *o) { if (o) { o->binds--; maybe_free(o); } }

struct Fmt { u32 d3d; MTLPixelFormat mtl; int bytes, block; u8 conv; const char *sw; };   // conv: 1 565, 2 1555, 3 x555, 4 4444, 5 888, 6 332/P8
static const Fmt FMTS[] = {
    {21, MTLPixelFormatBGRA8Unorm, 4, 1, 0, nullptr}, {22, MTLPixelFormatBGRA8Unorm, 4, 1, 0, "rgb1"}, {23, MTLPixelFormatBGRA8Unorm, 2, 1, 1, nullptr}, {25, MTLPixelFormatBGRA8Unorm, 2, 1, 2, nullptr}, {24, MTLPixelFormatBGRA8Unorm, 2, 1, 3, nullptr}, {26, MTLPixelFormatBGRA8Unorm, 2, 1, 4, nullptr}, {20, MTLPixelFormatBGRA8Unorm, 3, 1, 5, nullptr},
    {32, MTLPixelFormatRGBA8Unorm, 4, 1, 0, nullptr}, {28, MTLPixelFormatA8Unorm, 1, 1, 0, nullptr}, {50, MTLPixelFormatR8Unorm, 1, 1, 0, "rrr1"}, {51, MTLPixelFormatRG8Unorm, 2, 1, 0, "rrrg"}, {60, MTLPixelFormatRG8Snorm, 2, 1, 0, "rg11"}, {63, MTLPixelFormatRGBA8Snorm, 4, 1, 0, nullptr}, {64, MTLPixelFormatRG16Snorm, 4, 1, 0, "rg11"}, {34, MTLPixelFormatRG16Unorm, 4, 1, 0, "rg11"}, {36, MTLPixelFormatRGBA16Unorm, 8, 1, 0, nullptr},
    {0x31545844, MTLPixelFormatBC1_RGBA, 8, 4, 0, nullptr}, {0x32545844, MTLPixelFormatBC2_RGBA, 16, 4, 0, nullptr}, {0x33545844, MTLPixelFormatBC2_RGBA, 16, 4, 0, nullptr}, {0x34545844, MTLPixelFormatBC3_RGBA, 16, 4, 0, nullptr}, {0x35545844, MTLPixelFormatBC3_RGBA, 16, 4, 0, nullptr},
    {111, MTLPixelFormatR16Float, 2, 1, 0, "r111"}, {112, MTLPixelFormatRG16Float, 4, 1, 0, "rg11"}, {113, MTLPixelFormatRGBA16Float, 8, 1, 0, nullptr}, {114, MTLPixelFormatR32Float, 4, 1, 0, "r111"}, {115, MTLPixelFormatRG32Float, 8, 1, 0, "rg11"}, {116, MTLPixelFormatRGBA32Float, 16, 1, 0, nullptr},
    {75, MTLPixelFormatDepth32Float_Stencil8, 4, 1, 0, nullptr}, {77, MTLPixelFormatDepth32Float_Stencil8, 4, 1, 0, nullptr}, {79, MTLPixelFormatDepth32Float_Stencil8, 4, 1, 0, nullptr}, {80, MTLPixelFormatDepth32Float_Stencil8, 2, 1, 0, nullptr}, {71, MTLPixelFormatDepth32Float_Stencil8, 4, 1, 0, nullptr}, {73, MTLPixelFormatDepth32Float_Stencil8, 2, 1, 0, nullptr}, {70, MTLPixelFormatDepth32Float_Stencil8, 2, 1, 0, nullptr}};
static const Fmt *fmt_(u32 f) { for (auto &x : FMTS) if (x.d3d == f) return &x; return nullptr; }
static bool depth_fmt(u32 f) { return f >= 70 && f <= 83; }

struct Level { u32 mem = 0, row = 0, slice = 0; int w, h, d; bool dirty = false; u32 surf = 0; int lock = 0; };
struct Texture : Object {
    const Fmt *f; u32 format; int w, h, d, levels, faces = 1, samples = 1; u32 usage, pool; bool solo = false, rt = false, ds = false, any = false, autogen = false;
    id<MTLTexture> mtl, view, ms, srgb; u64 used = 0; vector<Level> lv;
    Level &at(int face, int l) { return lv[face * levels + l]; }
    ~Texture() { for (auto &l : lv) if (l.mem) gfree(l.mem); }
};
struct Surface : Object { Texture *t; int face, level; };
struct Buffer : Object { u32 mem, size, usage, fvf, format, pool; id<MTLBuffer> mtl; u64 used = 0; u32 lo = 0, hi = 0; u32 l_off = 0, l_size = 0, l_flags = 0; int lock = 0; ~Buffer() { gfree(mem); } };
struct Elem { u16 stream, off; u8 type, method, usage, index; };
struct Decl : Object { vector<Elem> e; u32 fvf = 0; bool rhw = false; };
struct Shader : Object { vector<u32> code; ShaderInfo si; std::map<std::string, id<MTLFunction>> fn; };
struct Item { u16 kind; u32 idx; };
struct Block : Object { vector<Item> it; vector<vector<u8>> data; };
struct Query : Object { u32 type; };

// ---------------------------------------------------------------- the device's state
struct Lit { u32 v[26]; };                                 // D3DLIGHT9
enum SK : u16 { S_RS, S_TSS, S_SAMP, S_TEX, S_STREAM, S_INDEX, S_DECL, S_VS, S_PS, S_VC, S_PC, S_VI, S_PI, S_VB, S_PB, S_X, S_MAT, S_LIGHT, S_LIGHTON, S_PLANE, S_VIEW, S_SCISSOR };
struct Stream { u32 buf, off, stride, freq; };
struct State {
    u32 rs[256], tss[8][33], samp[21][14], tex[21]; Stream stream[16]; u32 index, decl, vs, ps; float vc[256][4], pc[224][4]; i32 vi[16][4], pi[16][4]; u32 vb[16], pb[16];
    float x[264][16]; float mat[17]; float plane[6][4]; u32 view[6]; i32 scissor[4];
} st;
// The games number their lights upwards and never reuse a number, so there is no highest one. Those switched on are kept in order.
struct Lamp { Lit l = {}; u32 on = 0; Lamp() { l.v[0] = 3; l.v[1] = l.v[2] = l.v[3] = l.v[18] = FB(1.f); } };
static std::unordered_map<u32, Lamp> lamps; static std::set<u32> lamps_on;
static Block *recording;
static void *slot(int k, int i, u32 *n) {
#define AT(F, X) *n = sizeof(X); return &(X)
    switch (k) {
    case S_RS: AT(,st.rs[i]); case S_TSS: AT(,st.tss[i >> 8][i & 255]); case S_SAMP: AT(,st.samp[i >> 8][i & 255]); case S_TEX: AT(,st.tex[i]); case S_STREAM: AT(,st.stream[i]); case S_INDEX: AT(,st.index); case S_DECL: AT(,st.decl); case S_VS: AT(,st.vs); case S_PS: AT(,st.ps);
    case S_VC: AT(,st.vc[i]); case S_PC: AT(,st.pc[i]); case S_VI: AT(,st.vi[i]); case S_PI: AT(,st.pi[i]); case S_VB: AT(,st.vb[i]); case S_PB: AT(,st.pb[i]); case S_X: AT(,st.x[i]); case S_MAT: AT(,st.mat); case S_LIGHT: AT(,lamps[i].l); case S_LIGHTON: AT(,lamps[i].on); case S_PLANE: AT(,st.plane[i]); case S_VIEW: AT(,st.view);
    }
    AT(,st.scissor);
}
static bool holds(int k) { return k == S_TEX || k == S_STREAM || k == S_INDEX || k == S_DECL || k == S_VS || k == S_PS; }
static bool dirty_vc = true, dirty_pc = true, dirty_u = true;
static void set_state(int k, int i, const void *v) {
    u32 n; void *p = slot(k, i, &n);
    if (recording) {
        for (size_t j = 0; j < recording->it.size(); j++) if (recording->it[j].kind == k && recording->it[j].idx == i) { auto &d = recording->data[j]; if (holds(k)) { hold(obj_(*(u32 *)v)); drop(obj_(*(u32 *)d.data())); } memcpy(d.data(), v, n); return; }
        if (holds(k)) hold(obj_(*(u32 *)v));
        recording->it.push_back({u16(k), u32(i)}); recording->data.emplace_back((u8 *)v, (u8 *)v + n); return;
    }
    if (!memcmp(p, v, n)) return;
    if (holds(k)) { u32 o = *(u32 *)p, w = *(u32 *)v; if (o != w) { hold(obj_(w)); memcpy(p, v, n); drop(obj_(o)); return; } }
    memcpy(p, v, n);
    if (k == S_LIGHTON) { if (*(u32 *)v) lamps_on.insert(i); else lamps_on.erase(i); }
    if (k == S_VC) dirty_vc = true; else if (k == S_PC) dirty_pc = true; else dirty_u = true;
}
static void set1(int k, int i, u32 v) { set_state(k, i, &v); }

// ---------------------------------------------------------------- Metal
static id<MTLDevice> dev; static id<MTLCommandQueue> queue; static id<MTLCommandBuffer> cmd, upcmd; static id<MTLRenderCommandEncoder> enc; static id<MTLBlitCommandEncoder> upblit;
static u64 serial = 1; static std::atomic<u64> done_serial{0};   // the command buffer being filled; the last one the GPU finished
static dispatch_semaphore_t frames;
struct Chunk { id<MTLBuffer> b; u64 serial; }; static vector<Chunk> chunks_free; static id<MTLBuffer> ring; static u32 ring_at; static vector<Chunk> pool_;
static const u32 RING = 8 << 20;
static u32 dev_guest, d3d_guest; static u32 rt0, ds0, back, autods; static u32 pp[14]; static bool have_dev; static int draws, frame_no;
static u32 passes;
// Passes that stay open together. An add-on draws each object into the shadows and on the screen in turn; a new pass at every change would be
// hundreds of them. So a pass waits while another is drawn, each in its own command buffer, for as long as neither reads or writes what the other writes:
// then their order makes no difference. Anything else ends them all.
struct Pass { id<MTLRenderCommandEncoder> enc; id<MTLCommandBuffer> cmd; id<MTLTexture> rt, ds; int face, level; const void *wr[2]; vector<const void *> reads; };
static vector<Pass> open_; static int now_ = -1;
static vector<id<MTLCommandBuffer>> sent; static std::shared_ptr<std::atomic<int>> unfinished;   // of this serial: committed already; how many the GPU has not finished
static struct { bool c, d, s; double r, g, b, a, z; u32 st; } clr;
static void next_ring(u32 need) {
    if (ring) chunks_free.push_back({ring, serial}); ring = nil; ring_at = 0;
    if (need <= RING) for (size_t k = 0; k < chunks_free.size(); k++) if (chunks_free[k].serial <= done_serial && chunks_free[k].b.length == RING) { ring = chunks_free[k].b; chunks_free.erase(chunks_free.begin() + k); return; }
    for (size_t k = 0; k < chunks_free.size();) if (chunks_free[k].b.length != RING && chunks_free[k].serial <= done_serial) chunks_free.erase(chunks_free.begin() + k); else k++;
    ring = [dev newBufferWithLength:std::max(need, RING) options:MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined];
}
static u8 *ring_get(u32 n, id<MTLBuffer> *b, NSUInteger *off) { if (!ring || ring_at + n > ring.length) next_ring(n); *b = ring; *off = ring_at; u8 *p = (u8 *)ring.contents + ring_at; ring_at += (n + 255) & ~255u; return p; }
static id<MTLCommandBuffer> command() { if (!cmd) cmd = [queue commandBuffer]; return cmd; }
static void send_uploads() { if (upblit) { [upblit endEncoding]; upblit = nil; [upcmd commit]; upcmd = nil; } }
static void send(id<MTLCommandBuffer> c) {
    u64 s = serial; auto left = unfinished; [c addCompletedHandler:^(id<MTLCommandBuffer> b) { if (b.error) logf_("[metal] %s", b.error.localizedDescription.UTF8String); if (--*left == 0) done_serial = s; }];
    [c commit]; sent.push_back(c);
}
static void end_pass() {
    if (open_.empty()) return;
    for (auto &p : open_) [p.enc endEncoding]; enc = nil; now_ = -1;
    if (open_.size() > 1) {                                  // the last one's command buffer goes on
        send_uploads(); if (!unfinished) unfinished = std::make_shared<std::atomic<int>>(1);
        for (size_t k = 0; k + 1 < open_.size(); k++) { ++*unfinished; send(open_[k].cmd); } cmd = open_.back().cmd;
    }
    open_.clear();
}
static void flush(bool wait = false) {
    end_pass(); send_uploads();
    if (!cmd) { if (!wait) return; command(); }
    if (!unfinished) unfinished = std::make_shared<std::atomic<int>>(1);
    send(cmd); serial++; unfinished = nullptr; cmd = nil; vector<id<MTLCommandBuffer>> w; w.swap(sent);
    if (wait) UNLOCKED(for (auto c : w) [c waitUntilCompleted]);
}
static id<MTLBlitCommandEncoder> uploader() { if (!upblit) { upcmd = [queue commandBuffer]; upblit = [upcmd blitCommandEncoder]; } return upblit; }

static void level_size(const Fmt *f, int w, int h, u32 *row, int *rows) { int bw = (w + f->block - 1) / f->block, bh = (h + f->block - 1) / f->block; *row = bw * f->bytes; if (f->block == 1) *row = (*row + 3) & ~3u; *rows = bh; }
static MTLTextureSwizzle swz(char c) { return c == 'r' ? MTLTextureSwizzleRed : c == 'g' ? MTLTextureSwizzleGreen : c == 'b' ? MTLTextureSwizzleBlue : c == 'a' ? MTLTextureSwizzleAlpha : MTLTextureSwizzleOne; }
static void make_mtl(Texture *t) {
    if (t->mtl || t->pool == 2 || t->pool == 3) return;
    MTLTextureDescriptor *d = [MTLTextureDescriptor new];
    d.textureType = t->faces == 6 ? MTLTextureTypeCube : t->d > 1 || t->kind == KVOLUME ? MTLTextureType3D : MTLTextureType2D; d.pixelFormat = t->f->mtl; d.width = t->w; d.height = t->h; d.depth = t->d; d.mipmapLevelCount = t->levels; d.storageMode = MTLStorageModePrivate;
    d.usage = MTLTextureUsageShaderRead | (t->rt || t->ds ? MTLTextureUsageRenderTarget : 0) | (t->f->sw ? MTLTextureUsagePixelFormatView : 0);
    t->mtl = [dev newTextureWithDescriptor:d]; t->view = t->mtl; if (!t->mtl) fatal("Metal: no texture %dx%d", t->w, t->h);
    if (t->f->sw) { const char *s = t->f->sw; t->view = [t->mtl newTextureViewWithPixelFormat:d.pixelFormat textureType:d.textureType levels:NSMakeRange(0, t->levels) slices:NSMakeRange(0, t->faces) swizzle:MTLTextureSwizzleChannelsMake(swz(s[0]), swz(s[1]), swz(s[2]), swz(s[3]))]; }
    if (t->samples > 1) { d.textureType = MTLTextureType2DMultisample; d.sampleCount = t->samples; d.mipmapLevelCount = 1; d.usage = MTLTextureUsageRenderTarget; t->ms = [dev newTextureWithDescriptor:d]; }
}
// The texture as a shader is to see it: with its colours made linear first if the sampler says so
static id<MTLTexture> seen_as(Texture *t, int s) {
    if (!st.samp[s][11] || !t->mtl) return t->view;
    if (t->srgb) return t->srgb;
    MTLPixelFormat f = t->f->mtl; f = f == MTLPixelFormatBGRA8Unorm ? MTLPixelFormatBGRA8Unorm_sRGB : f == MTLPixelFormatRGBA8Unorm ? MTLPixelFormatRGBA8Unorm_sRGB : f == MTLPixelFormatBC1_RGBA ? MTLPixelFormatBC1_RGBA_sRGB : f == MTLPixelFormatBC2_RGBA ? MTLPixelFormatBC2_RGBA_sRGB : f == MTLPixelFormatBC3_RGBA ? MTLPixelFormatBC3_RGBA_sRGB : f;
    if (f == t->f->mtl) return t->view;
    return t->srgb = [t->mtl newTextureViewWithPixelFormat:f textureType:t->view.textureType levels:NSMakeRange(0, t->levels) slices:NSMakeRange(0, t->faces) swizzle:t->view.swizzle];
}
static Texture *new_texture(int w, int h, int dd, int levels, u32 usage, u32 format, u32 pool, int faces, Kind k, int samples = 1) {
    const Fmt *f = fmt_(format); if (!f) { logf_("[d3d] format %x is not supported", format); return nullptr; }
    Texture *t = new Texture; t->kind = k; t->f = f; t->format = format; t->w = w; t->h = h; t->d = dd; t->usage = usage; t->pool = pool; t->faces = faces; t->rt = usage & 1; t->ds = usage & 2; t->autogen = usage & 0x400; t->samples = samples;
    int full = 1; while ((std::max(std::max(w, h), dd) >> full) > 0) full++;
    t->levels = levels <= 0 || levels > full ? full : levels; if (t->autogen) t->levels = full;
    for (int fc = 0; fc < faces; fc++) for (int l = 0; l < t->levels; l++) { Level v; v.w = std::max(1, w >> l); v.h = std::max(1, h >> l); v.d = std::max(1, dd >> l); int rows; level_size(f, v.w, v.h, &v.row, &rows); v.slice = v.row * rows; t->lv.push_back(v); }
    return t;
}
static u32 level_mem(Texture *t, int face, int l) { Level &v = t->at(face, l); if (!v.mem) { v.mem = galloc(v.slice * v.d + 16); if (!v.mem) fatal("out of memory for textures"); } return v.mem; }
static void convert(const Fmt *f, const u8 *s, u8 *o, int w) {
    u32 *d = (u32 *)o; const u16 *p = (const u16 *)s;
    auto x5 = [](u32 v) { return v << 3 | v >> 2; };
    switch (f->conv) {
    case 1: for (int i = 0; i < w; i++) { u32 v = p[i], g = v >> 5 & 63; d[i] = 0xff000000 | x5(v >> 11) << 16 | (g << 2 | g >> 4) << 8 | x5(v & 31); } break;
    case 2: case 3: for (int i = 0; i < w; i++) { u32 v = p[i]; d[i] = (f->conv == 3 || v >> 15 ? 0xff000000 : 0) | x5(v >> 10 & 31) << 16 | x5(v >> 5 & 31) << 8 | x5(v & 31); } break;
    case 4: for (int i = 0; i < w; i++) { u32 v = p[i]; v = (v & 0xf000) << 12 | (v & 0xf00) << 8 | (v & 0xf0) << 4 | (v & 15); d[i] = v | v << 4; } break;
    case 5: for (int i = 0; i < w; i++) d[i] = 0xff000000 | s[3 * i + 2] << 16 | s[3 * i + 1] << 8 | s[3 * i]; break;
    }
}
static void upload(Texture *t) {                             // what the program changed goes to the GPU
    if (!t->any) return; make_mtl(t); t->any = false;
    if (t->used == serial) flush();                          // drawn with already: keep the order
    for (int fc = 0; fc < t->faces; fc++) for (int l = 0; l < t->levels; l++) {
        Level &v = t->at(fc, l); if (!v.dirty) continue; v.dirty = false; if (!v.mem) continue;
        int rows; u32 row; level_size(t->f, v.w, v.h, &row, &rows); id<MTLBuffer> b; NSUInteger off;
        if (t->f->conv) { u8 *o = ring_get(4 * v.w * v.h * v.d, &b, &off); for (int z = 0; z < v.d; z++) for (int y = 0; y < v.h; y++) convert(t->f, M + v.mem + v.slice * z + v.row * y, o + 4 * v.w * (v.h * z + y), v.w); row = 4 * v.w; rows = v.h; }
        else { u8 *o = ring_get(v.slice * v.d, &b, &off); memcpy(o, M + v.mem, v.slice * v.d); }
        [uploader() copyFromBuffer:b sourceOffset:off sourceBytesPerRow:row sourceBytesPerImage:row * rows sourceSize:MTLSizeMake(v.w, v.h, v.d) toTexture:t->mtl destinationSlice:fc destinationLevel:l destinationOrigin:MTLOriginMake(0, 0, 0)];
    }
    if (t->autogen && t->levels > 1) [uploader() generateMipmapsForTexture:t->mtl];
}
static id<MTLBuffer> buffer(Buffer *b) {
    if (b->hi > b->lo || !b->mtl) {
        if (!b->mtl || b->used > done_serial) {
            if (b->mtl) pool_.push_back({b->mtl, b->used}); b->mtl = nil;
            for (size_t k = 0; k < pool_.size() && k < 64; k++) if (pool_[k].b.length == b->size && pool_[k].serial <= done_serial) { b->mtl = pool_[k].b; pool_.erase(pool_.begin() + k); break; }
            if (!b->mtl) b->mtl = [dev newBufferWithLength:b->size options:MTLResourceStorageModeShared];
            b->lo = 0; b->hi = b->size;
        }
        memcpy((u8 *)b->mtl.contents + b->lo, M + b->mem + b->lo, b->hi - b->lo); b->lo = b->hi = 0;
        if (pool_.size() > 256) pool_.erase(pool_.begin(), pool_.begin() + 128);
    }
    b->used = serial; return b->mtl;
}
static id<MTLFunction> compile(const std::string &s, const char *name) {
    if (s.empty()) return nil; NSError *e = nil; static MTLCompileOptions *o; if (!o) { o = [MTLCompileOptions new]; o.languageVersion = MTLLanguageVersion3_0; o.preserveInvariance = YES; }
    id<MTLLibrary> l = [dev newLibraryWithSource:@(s.c_str()) options:o error:&e]; if (!l) { logf_("[shader] %s\n%s", e.localizedDescription.UTF8String, s.c_str()); return nil; } return [l newFunctionWithName:@(name)];
}

// ---------------------------------------------------------------- drawing
static Texture *surf_tex(u32 s) { return s ? as<Surface>(s)->t : nullptr; }
static void begin_pass(const vector<const void *> &reads = {}) {       // reads: the textures drawn into that what follows looks at
    Surface *r = as<Surface>(rt0), *d = ds0 ? as<Surface>(ds0) : nullptr; if (r) { make_mtl(r->t); upload(r->t); } if (d) make_mtl(d->t);
    id<MTLTexture> mr = r ? r->t->ms ?: r->t->mtl : nil, md = d ? d->t->ms ?: d->t->mtl : nil; const void *wr[2] = {r ? r->t : nullptr, d ? d->t : nullptr};
    auto has = [](auto &v, const void *t) { return t && std::find(std::begin(v), std::end(v), t) != std::end(v); };
    int at = -1; bool clash = clr.c || clr.d || clr.s || open_.size() >= 4;
    for (int k = 0; k < (int)open_.size(); k++) {
        Pass &p = open_[k]; if (p.rt == mr && p.ds == md && (!r || (p.face == r->face && p.level == r->level))) { at = k; continue; }
        for (auto t : wr) if (has(p.reads, t) || has(p.wr, t)) clash = true; for (auto t : reads) if (has(p.wr, t)) clash = true;
    }
    if (at >= 0 && open_.size() >= 4 && !clr.c && !clr.d && !clr.s) { clash = false; for (int k = 0; k < (int)open_.size(); k++) if (k != at) { Pass &p = open_[k]; for (auto t : wr) if (has(p.reads, t) || has(p.wr, t)) clash = true; for (auto t : reads) if (has(p.wr, t)) clash = true; } }
    if (at >= 0 && !clash) { now_ = at; Pass &p = open_[at]; enc = p.enc; for (auto t : reads) if (!has(p.reads, t)) p.reads.push_back(t); return; }
    if (clash) end_pass();
    MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor];
    if (r) { Texture *t = r->t; make_mtl(t); upload(t); auto ca = p.colorAttachments[0]; ca.texture = t->ms ?: t->mtl; ca.level = t->ms ? 0 : r->level; ca.slice = r->face; ca.loadAction = clr.c ? MTLLoadActionClear : MTLLoadActionLoad; ca.clearColor = MTLClearColorMake(clr.r, clr.g, clr.b, clr.a); if (t->ms) { ca.resolveTexture = t->mtl; ca.storeAction = MTLStoreActionStoreAndMultisampleResolve; } else ca.storeAction = MTLStoreActionStore; t->used = serial; }
    if (d) { Texture *t = d->t; make_mtl(t); p.depthAttachment.texture = p.stencilAttachment.texture = t->ms ?: t->mtl; p.depthAttachment.loadAction = clr.d ? MTLLoadActionClear : MTLLoadActionLoad; p.stencilAttachment.loadAction = clr.s ? MTLLoadActionClear : MTLLoadActionLoad; p.depthAttachment.clearDepth = clr.z; p.stencilAttachment.clearStencil = clr.st; p.depthAttachment.storeAction = p.stencilAttachment.storeAction = MTLStoreActionStore; t->used = serial; }
    clr.c = clr.d = clr.s = false; id<MTLCommandBuffer> c = open_.empty() ? command() : [queue commandBuffer]; enc = [c renderCommandEncoderWithDescriptor:p]; passes++;
    now_ = (int)open_.size(); open_.push_back({enc, c, mr, md, r ? r->face : 0, r ? r->level : 0, {wr[0], wr[1]}, reads});
    if (!enc) fatal("Metal: no render pass");
}
static void apply_clears() { if (clr.c || clr.d || clr.s) { end_pass(); begin_pass(); } }

struct PipeKey { const void *vs, *ps; u32 blend, mask, cf, samples, ds; u32 strides[16]; Elem at[16]; u8 reg[16]; u32 nat; };
struct KeyHash { size_t operator()(const std::string &s) const { return std::hash<std::string>()(s); } };
static std::unordered_map<std::string, id<MTLRenderPipelineState>> pipes; static std::unordered_map<std::string, id<MTLFunction>> ff; static std::map<std::string, id<MTLDepthStencilState>> dss; static std::map<std::string, id<MTLSamplerState>> samps;
template <class T> static std::string bytes(const T &t) { return std::string((const char *)&t, sizeof t); }
static MTLVertexFormat vfmt(int t) { static const MTLVertexFormat v[] = {MTLVertexFormatFloat, MTLVertexFormatFloat2, MTLVertexFormatFloat3, MTLVertexFormatFloat4, MTLVertexFormatUChar4Normalized_BGRA, MTLVertexFormatUChar4, MTLVertexFormatShort2, MTLVertexFormatShort4, MTLVertexFormatUChar4Normalized, MTLVertexFormatShort2Normalized, MTLVertexFormatShort4Normalized, MTLVertexFormatUShort2Normalized, MTLVertexFormatUShort4Normalized, MTLVertexFormatUInt1010102Normalized, MTLVertexFormatInt1010102Normalized, MTLVertexFormatHalf2, MTLVertexFormatHalf4}; return t < 17 ? v[t] : MTLVertexFormatFloat4; }
static MTLBlendFactor bf(u32 v) { static const MTLBlendFactor f[] = {MTLBlendFactorZero, MTLBlendFactorZero, MTLBlendFactorOne, MTLBlendFactorSourceColor, MTLBlendFactorOneMinusSourceColor, MTLBlendFactorSourceAlpha, MTLBlendFactorOneMinusSourceAlpha, MTLBlendFactorDestinationAlpha, MTLBlendFactorOneMinusDestinationAlpha, MTLBlendFactorDestinationColor, MTLBlendFactorOneMinusDestinationColor, MTLBlendFactorSourceAlphaSaturated, MTLBlendFactorSourceAlpha, MTLBlendFactorOneMinusSourceAlpha, MTLBlendFactorBlendColor, MTLBlendFactorOneMinusBlendColor}; return v < 16 ? f[v] : MTLBlendFactorOne; }
static MTLBlendOperation bo(u32 v) { static const MTLBlendOperation f[] = {MTLBlendOperationAdd, MTLBlendOperationAdd, MTLBlendOperationSubtract, MTLBlendOperationReverseSubtract, MTLBlendOperationMin, MTLBlendOperationMax}; return v < 6 ? f[v] : MTLBlendOperationAdd; }
static MTLCompareFunction cf(u32 v) { return v >= 1 && v <= 8 ? (MTLCompareFunction)(v - 1) : MTLCompareFunctionAlways; }
static void color4(u32 v, float *o) { o[0] = (v >> 16 & 255) / 255.f; o[1] = (v >> 8 & 255) / 255.f; o[2] = (v & 255) / 255.f; o[3] = (v >> 24) / 255.f; }
#define RS(n) st.rs[n]
static float rsf(int n) { return F(st.rs[n]); }
enum { ZENABLE = 7, FILLMODE = 8, SHADEMODE = 9, ZWRITE = 14, ALPHATEST = 15, SRCBLEND = 19, DESTBLEND = 20, CULLMODE = 22, ZFUNC = 23, ALPHAREF = 24, ALPHAFUNC = 25, ALPHABLEND = 27, FOGENABLE = 28, SPECULAR = 29, FOGCOLOR = 34, FOGTABLE = 35, FOGSTART = 36, FOGEND = 37, FOGDENSITY = 38, RANGEFOG = 48, STENCIL = 52, SFAIL, SZFAIL, SPASS, SFUNC, SREF, SMASK, SWMASK, TFACTOR = 60, CLIPPING = 136, LIGHTING = 137, AMBIENT = 139, FOGVERTEX = 140, COLORVERTEX = 141, LOCALVIEWER = 142, NORMALIZE = 143, DIFFSRC = 145, SPECSRC = 146, AMBSRC = 147, EMISSRC = 148, VBLEND = 151, CLIPPLANES = 152, PSIZE_ = 154, PSIZEMIN, PSPRITE, PSCALE, PSCALEA, PSCALEB, PSCALEC, PSIZEMAX = 166, COLORWRITE = 168, BLENDOP = 171, SCISSOR = 174, SLOPEBIAS = 175, TWOSIDED = 185, CCWSFAIL, CCWZFAIL, CCWPASS, CCWFUNC, BLENDFACTOR = 193, DEPTHBIAS = 195, SEPALPHA = 206, SRCBLENDA, DESTBLENDA, BLENDOPA };

static void mul(const float *a, const float *b, float *o) { float t[16]; for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) t[4 * i + j] = a[4 * i] * b[j] + a[4 * i + 1] * b[4 + j] + a[4 * i + 2] * b[8 + j] + a[4 * i + 3] * b[12 + j]; memcpy(o, t, 64); }
// Without a vertex shader the clip planes lie in the world. The shaders have positions as the eye sees them, so the planes go there.
static void planes_to_view(float (*p)[4]) {
    const float *v = st.x[2]; float c[9] = {v[5] * v[10] - v[6] * v[9], v[2] * v[9] - v[1] * v[10], v[1] * v[6] - v[2] * v[5], v[6] * v[8] - v[4] * v[10], v[0] * v[10] - v[2] * v[8], v[2] * v[4] - v[0] * v[6], v[4] * v[9] - v[5] * v[8], v[1] * v[8] - v[0] * v[9], v[0] * v[5] - v[1] * v[4]};
    float det = v[0] * c[0] + v[1] * c[3] + v[2] * c[6]; if (det == 0) return;
    for (int k = 0; k < 6; k++) { float q[3]; for (int i = 0; i < 3; i++) q[i] = (c[3 * i] * p[k][0] + c[3 * i + 1] * p[k][1] + c[3 * i + 2] * p[k][2]) / det; p[k][3] -= v[12] * q[0] + v[13] * q[1] + v[14] * q[2]; memcpy(p[k], q, 12); }
}
static int fixed_uniforms(FVUni &f, const FVKey &k) {
    float *view = st.x[2]; for (int j = 0; j <= k.blend; j++) mul(st.x[256 + j], view, f.wv[j]); memcpy(f.proj, st.x[3], 64);
    float *m = f.wv[0], c[9] = {m[5] * m[10] - m[6] * m[9], m[6] * m[8] - m[4] * m[10], m[4] * m[9] - m[5] * m[8], m[2] * m[9] - m[1] * m[10], m[0] * m[10] - m[2] * m[8], m[1] * m[8] - m[0] * m[9], m[1] * m[6] - m[2] * m[5], m[2] * m[4] - m[0] * m[6], m[0] * m[5] - m[1] * m[4]};
    float det = m[0] * c[0] + m[1] * c[1] + m[2] * c[2]; if (det == 0) det = 1; for (int j = 0; j < 3; j++) for (int i = 0; i < 3; i++) f.nrm[j][i] = c[3 * j + i] / det;
    for (int j = 0; j < 8; j++) memcpy(f.tex[j], st.x[16 + j], 64);
    color4(RS(AMBIENT), f.ambient); memcpy(f.md, st.mat, 16); memcpy(f.ma, st.mat + 4, 16); memcpy(f.ms, st.mat + 8, 16); memcpy(f.me, st.mat + 12, 16);
    f.vp[0] = st.view[0]; f.vp[1] = st.view[1]; f.vp[2] = 1.f / st.view[2]; f.vp[3] = 1.f / st.view[3]; f.scale[0] = rsf(PSCALEA); f.scale[1] = rsf(PSCALEB); f.scale[2] = rsf(PSCALEC); f.scale[3] = st.mat[16];
    int n = 0; if (k.lighting) for (u32 j : lamps_on) { if (n == 8) break;
        const u32 *l = lamps[j].l.v; const float *g = (const float *)l; Light &o = f.light[n++]; memcpy(o.diffuse, g + 1, 16); memcpy(o.specular, g + 5, 16); memcpy(o.ambient, g + 9, 16);
        const float *p = g + 13, *d = g + 16; for (int i = 0; i < 3; i++) { o.pos[i] = p[0] * view[i] + p[1] * view[4 + i] + p[2] * view[8 + i] + view[12 + i]; o.dir[i] = d[0] * view[i] + d[1] * view[4 + i] + d[2] * view[8 + i]; }
        float ln = sqrtf(o.dir[0] * o.dir[0] + o.dir[1] * o.dir[1] + o.dir[2] * o.dir[2]); if (ln > 0) for (int i = 0; i < 3; i++) o.dir[i] /= ln;
        o.att[3] = g[19]; o.spot[2] = g[20]; o.att[0] = g[21]; o.att[1] = g[22]; o.att[2] = g[23]; o.spot[0] = cosf(g[24] / 2); o.spot[1] = cosf(g[25] / 2);
    }
    return n;
}
static id<MTLSamplerState> sampler(int s) {
    u32 *v = st.samp[s]; u32 k[8] = {v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[9] | v[10] << 8}; auto &e = samps[bytes(k)]; if (e) return e;
    static const MTLSamplerAddressMode m[] = {MTLSamplerAddressModeRepeat, MTLSamplerAddressModeRepeat, MTLSamplerAddressModeMirrorRepeat, MTLSamplerAddressModeClampToEdge, MTLSamplerAddressModeClampToBorderColor, MTLSamplerAddressModeMirrorClampToEdge}; MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
    d.sAddressMode = m[v[1] % 6]; d.tAddressMode = m[v[2] % 6]; d.rAddressMode = m[v[3] % 6]; d.magFilter = v[5] >= 2 ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest; d.minFilter = v[6] >= 2 ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest; d.mipFilter = v[7] == 0 ? MTLSamplerMipFilterNotMipmapped : v[7] == 1 ? MTLSamplerMipFilterNearest : MTLSamplerMipFilterLinear;
    d.borderColor = v[4] >> 24 < 128 ? MTLSamplerBorderColorTransparentBlack : (v[4] & 0xffffff) > 0x7fffff ? MTLSamplerBorderColorOpaqueWhite : MTLSamplerBorderColorOpaqueBlack; d.lodMinClamp = v[9]; if (v[6] == 3 || v[5] == 3) d.maxAnisotropy = std::min(16u, std::max(1u, v[10]));
    static float want = env("CIV_ANISO") ? atoi(env("CIV_ANISO")) : 0; if (want > 1 && v[6] >= 2 && v[7] >= 1) d.maxAnisotropy = want;
    return e = [dev newSamplerStateWithDescriptor:d];
}
static id<MTLTexture> blank(int type) {                      // what an empty stage gives
    static id<MTLTexture> t[5]; if (t[type]) return t[type]; MTLTextureDescriptor *d = [MTLTextureDescriptor new]; d.textureType = type == 3 ? MTLTextureTypeCube : type == 4 ? MTLTextureType3D : MTLTextureType2D; d.pixelFormat = MTLPixelFormatBGRA8Unorm; d.width = d.height = 1; d.storageMode = MTLStorageModeShared; t[type] = [dev newTextureWithDescriptor:d];
    u32 v = 0xff000000; for (int f = 0; f < (type == 3 ? 6 : 1); f++) [t[type] replaceRegion:MTLRegionMake3D(0, 0, 0, 1, 1, 1) mipmapLevel:0 slice:f withBytes:&v bytesPerRow:4 bytesPerImage:4]; return t[type];
}
static int tex_type(u32 g) { Object *o = obj_(g); return !o ? 0 : o->kind == KCUBE ? 3 : o->kind == KVOLUME ? 4 : 2; }
static u32 vertices(u32 prim, u32 n) { switch (prim) { case 1: return n; case 2: return 2 * n; case 3: return n + 1; case 4: return 3 * n; default: return n + 2; } }
static bool logged(const char *s) { static std::map<std::string, int> m; return m[s]++ > 0; }

static FILE *drive_log; extern "C" char drive_shot[]; extern "C" volatile int drive_want;
struct Draw { u32 prim, count; bool indexed; i32 base; u32 start; id<MTLBuffer> vb, ib; NSUInteger voff, ioff; u32 stride; bool wide; const u8 *icpu; };   // vb: data given with the call
static id<MTLBuffer> last_u[2]; static NSUInteger off_u[4];
static u32 draw(const Draw &d) {
    if (!d.count) return OK;
    if (!rt0 || !st.decl) return INVALIDCALL;
    Decl *dc = as<Decl>(st.decl); Shader *vs = dc->rhw ? nullptr : as<Shader>(st.vs), *ps = as<Shader>(st.ps); bool points = d.prim == 1; u32 planes = RS(CLIPPING) ? RS(CLIPPLANES) & 63 : 0;
    // ---- textures first: sending them may start a new pass
    u32 want = ps ? ps->si.samplers : 0; if (!ps) for (int j = 0; j < 8 && st.tss[j][1] > 1; j++) want |= 1 << j;
    for (int j = 0; j < 16; j++) if (want >> j & 1 && st.tex[j]) { Texture *t = as<Texture>(st.tex[j]); make_mtl(t); upload(t); }
    u32 vwant = vs ? vs->si.samplers & 15 : 0; for (int j = 0; j < 4; j++) if (vwant >> j & 1 && st.tex[17 + j]) { Texture *t = as<Texture>(st.tex[17 + j]); make_mtl(t); upload(t); t->used = serial; }
    for (int j = 0; j < 16; j++) if (want >> j & 1 && st.tex[j]) { Texture *t = as<Texture>(st.tex[j]); if (t == surf_tex(rt0) && !t->ms) { if (!logged("feedback")) logf_("[d3d] a texture is drawn into while read"); } if (t->rt && enc && t->used == serial && t != surf_tex(rt0)) {} t->used = serial; }
    static vector<const void *> reads; reads.clear(); auto look = [&](int j) { Texture *t = st.tex[j] ? as<Texture>(st.tex[j]) : nullptr; if (t && (t->rt || t->ds)) reads.push_back(t); };
    for (int j = 0; j < 16; j++) if (want >> j & 1) look(j); for (int j = 0; j < 4; j++) if (vwant >> j & 1) look(17 + j);
    begin_pass(reads); draws++;
    if (drive_log) { Texture *t = surf_tex(rt0); fprintf(drive_log, "%4d rt %dx%d f%u%s rt=%x s%d ds=%x/%d prim %u n %u %s vs %x ps %x z%u/%u/%u at%u/%u/%u ab%u %u>%u cw%x cull%u fog%u st%u sc%u vp %u,%u %ux%u z%g-%g decl", draws, t->w, t->h, t->format, rt0 == back ? "B" : "", rt0, t->samples, ds0, ds0 ? surf_tex(ds0)->samples : 0, d.prim, d.count, d.vb ? "up" : "", st.vs, st.ps, RS(ZENABLE), RS(ZWRITE), RS(ZFUNC), RS(ALPHATEST), RS(ALPHAFUNC), RS(ALPHAREF), RS(ALPHABLEND), RS(SRCBLEND), RS(DESTBLEND), RS(COLORWRITE), RS(CULLMODE), RS(FOGENABLE), RS(STENCIL), RS(SCISSOR), st.view[0], st.view[1], st.view[2], st.view[3], F(st.view[4]), F(st.view[5])); for (auto &e : dc->e) fprintf(drive_log, " %d.%d:%d", e.usage, e.index, e.type); for (int j = 0; j < 16; j++) if (want >> j & 1) { Texture *x = st.tex[j] ? as<Texture>(st.tex[j]) : nullptr; if (x) fprintf(drive_log, " t%d=%x %dx%d/%d f%x%s", j, st.tex[j], x->w, x->h, x->levels, x->format, x->rt ? "RT" : ""); else fprintf(drive_log, " t%d none", j); } if (!ps) for (int j = 0; j < 8 && st.tss[j][1] > 1; j++) fprintf(drive_log, " s%d c%u(%x,%x) a%u(%x,%x) tc%x tt%x", j, st.tss[j][1], st.tss[j][2], st.tss[j][3], st.tss[j][4], st.tss[j][5], st.tss[j][6], st.tss[j][11], st.tss[j][24]); fprintf(drive_log, " tf%08x\n", RS(TFACTOR)); static u32 seenv; if (vs && st.vs != seenv) { seenv = st.vs; for (int j = 0; j < vs->si.nconst && j < 40; j++) fprintf(drive_log, "      c%d %g %g %g %g\n", j, st.vc[j][0], st.vc[j][1], st.vc[j][2], st.vc[j][3]); for (int j = 0; ps && j < ps->si.nconst; j++) fprintf(drive_log, "      pc%d %g %g %g %g\n", j, st.pc[j][0], st.pc[j][1], st.pc[j][2], st.pc[j][3]); Buffer *q = as<Buffer>(st.stream[0].buf); if (q) for (int v = 0; v < 3; v++) { u32 a = q->mem + st.stream[0].off + (d.base + v) * st.stream[0].stride; fprintf(drive_log, "      v"); for (u32 o = 0; o < st.stream[0].stride; o += 4) fprintf(drive_log, " %g", F(r32(a + o))); fprintf(drive_log, "\n"); } } }
    // ---- functions
    PipeKey pk; memset(&pk, 0, sizeof pk); id<MTLFunction> fv, fp; FVKey k; memset(&k, 0, sizeof k);
    auto add = [&](int reg, const Elem *e) { Elem z = {15, 0, 3, 255, 0, 0}; pk.at[pk.nat] = e ? *e : z; pk.at[pk.nat].usage = pk.at[pk.nat].index = 0; pk.reg[pk.nat++] = reg; if (e) pk.strides[e->stream] = d.vb ? d.stride : st.stream[e->stream].stride; };
    auto find = [&](int u, int i) -> const Elem * { for (auto &e : dc->e) if (e.usage == u && e.index == i) return &e; return nullptr; };
    if (vs) {
        VKey q; memset(&q, 0, sizeof q); q.clip = planes; q.points = points;
        for (auto &i : vs->si.in) { const Elem *e = find(i.usage, i.index); if (!e && i.usage == 0) e = find(9, 0); add(i.reg, e); if (e && e->type == 5) q.uint_ |= 1 << i.reg; if (e && (e->type == 6 || e->type == 7)) q.sint |= 1 << i.reg; }
        auto &f = vs->fn[bytes(q)]; if (!f) f = compile(shader_vertex(vs->code.data(), vs->si, q), "vs"); fv = f;
    } else {
        k.rhw = dc->rhw; k.clip = planes; k.points = points; const Elem *e = find(dc->rhw ? 9 : 0, 0); if (!e) return INVALIDCALL; add(0, e);
        if ((e = find(3, 0))) k.normal = 1, add(1, e); if ((e = find(10, 0))) k.diffuse = 1, add(2, e); if ((e = find(10, 1))) k.specular = 1, add(3, e); if (points && (e = find(4, 0))) k.psize = 1, add(5, e);
        if (RS(VBLEND) && RS(VBLEND) < 4 && (e = find(1, 0))) k.blend = RS(VBLEND), add(4, e);
        for (int j = 0; j < 8; j++) if ((e = find(5, j))) { static const u8 comps[] = {1, 2, 3, 4, 4, 4, 2, 4, 4, 2, 4, 2, 4, 3, 3, 2, 4}; k.in[j] = comps[e->type < 17 ? e->type : 3]; k.texcoords = j + 1; add(8 + j, e); }
        k.lighting = !k.rhw && RS(LIGHTING); k.normalize = RS(NORMALIZE) != 0; k.local = RS(LOCALVIEWER) != 0; k.spec_on = RS(SPECULAR) != 0; if (RS(COLORVERTEX)) { k.src_d = RS(DIFFSRC); k.src_s = RS(SPECSRC); k.src_a = RS(AMBSRC); k.src_e = RS(EMISSRC); }
        if (k.lighting) { int n = 0; for (u32 j : lamps_on) { if (n == 8) break; k.light[n++] = lamps[j].l.v[0]; } }
        if (RS(FOGENABLE) && !RS(FOGTABLE) && !k.rhw) k.fog = RS(FOGVERTEX); k.range = RS(RANGEFOG) != 0; k.pscale = RS(PSCALE) != 0;
        for (int j = 0; j < 8; j++) { u32 ti = st.tss[j][11]; k.index[j] = ti & 7; k.gen[j] = ti >> 16; k.count[j] = st.tss[j][24] & 7; }
        auto &f = ff[bytes(k)]; if (!f) f = compile(fixed_vertex(k), "vs"); fv = f;
    }
    PKey q; memset(&q, 0, sizeof q); if (RS(ALPHATEST) && RS(ALPHAFUNC) != 8) q.alpha = RS(ALPHAFUNC);
    if (RS(FOGENABLE)) { u32 t = RS(FOGTABLE); q.fog = t ? t + 1 : 1; const float *pj = st.x[3]; q.fog_w = !(pj[3] == 0 && pj[7] == 0 && pj[11] == 0 && pj[15] == 1); if (!t && !vs && !k.rhw && !RS(FOGVERTEX)) q.fog = 0; if (dc->rhw && !t && !k.specular) q.fog = 0; }
    q.points = points && RS(PSPRITE);
    for (int j = 0; j < 16; j++) if (want >> j & 1) q.tex[j] = st.tex[j] ? tex_type(st.tex[j]) : 2;
    if (!ps || (ps->si.major == 1 && ps->si.minor < 4)) for (int j = 0; j < 8; j++) if (st.tss[j][24] & 256) q.proj[j] = (st.tss[j][24] & 7) ? st.tss[j][24] & 7 : 4;
    if (ps) { auto &f = ps->fn[bytes(q)]; if (!f) f = compile(shader_pixel(ps->code.data(), ps->si, q), "ps"); fp = f; }
    else {
        FPKey p; memset(&p, 0, sizeof p); p.spec = RS(SPECULAR) != 0;
        for (int j = 0; j < 8; j++) { u32 *t = st.tss[j]; if (t[1] <= 1) break; auto &s = p.s[j]; s.cop = t[1]; s.c1 = t[2]; s.c2 = t[3]; s.aop = t[4]; s.a1 = t[5]; s.a2 = t[6]; s.c0 = t[26]; s.a0 = t[27]; s.res = t[28]; s.tex = st.tex[j] != 0; if (!s.tex) want &= ~(1u << j); }
        struct { FPKey p; PKey q; } key; memset(&key, 0, sizeof key); key.p = p; key.q = q; auto &f = ff[bytes(key)]; if (!f) f = compile(fixed_pixel(p, q), "ps"); fp = f;
    }
    if (!fv || !fp) return INVALIDCALL;
    // ---- pipeline
    Texture *rt = surf_tex(rt0), *ds = surf_tex(ds0); pk.vs = (__bridge void *)fv; pk.ps = (__bridge void *)fp; pk.cf = rt->f->mtl; pk.ds = ds != nullptr; pk.samples = rt->samples; pk.mask = RS(COLORWRITE) & 15;
    if (RS(ALPHABLEND)) { bool sep = RS(SEPALPHA); u32 s = RS(SRCBLEND), e = RS(DESTBLEND); if (s == 12) e = 6; if (s == 13) e = 5; pk.blend = 1 | s << 1 | e << 6 | RS(BLENDOP) << 11 | (sep ? RS(SRCBLENDA) : s) << 14 | (sep ? RS(DESTBLENDA) : e) << 19 | (sep ? RS(BLENDOPA) : RS(BLENDOP)) << 24; }
    auto &pipe = pipes[bytes(pk)];
    if (!pipe) {
        MTLRenderPipelineDescriptor *D = [MTLRenderPipelineDescriptor new]; D.vertexFunction = fv; D.fragmentFunction = fp; D.rasterSampleCount = pk.samples; MTLVertexDescriptor *v = [MTLVertexDescriptor vertexDescriptor]; auto ca = D.colorAttachments[0]; ca.pixelFormat = (MTLPixelFormat)pk.cf;
        for (u32 j = 0; j < pk.nat; j++) { bool none = pk.at[j].method == 255; auto at = v.attributes[pk.reg[j]]; at.format = vfmt(pk.at[j].type); at.offset = none ? 0 : pk.at[j].off; int bi = none ? 24 : 8 + pk.at[j].stream; at.bufferIndex = bi; auto l = v.layouts[bi]; if (none) { l.stride = 16; l.stepFunction = MTLVertexStepFunctionConstant; l.stepRate = 0; } else { u32 s = pk.strides[pk.at[j].stream]; if (s) l.stride = s; else { l.stride = 256; l.stepFunction = MTLVertexStepFunctionConstant; l.stepRate = 0; } } }
        D.vertexDescriptor = v; if (pk.ds) D.depthAttachmentPixelFormat = D.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8;
        ca.writeMask = (pk.mask & 1 ? MTLColorWriteMaskRed : 0) | (pk.mask & 2 ? MTLColorWriteMaskGreen : 0) | (pk.mask & 4 ? MTLColorWriteMaskBlue : 0) | (pk.mask & 8 ? MTLColorWriteMaskAlpha : 0);
        if (pk.blend) { ca.blendingEnabled = YES; ca.sourceRGBBlendFactor = bf(pk.blend >> 1 & 31); ca.destinationRGBBlendFactor = bf(pk.blend >> 6 & 31); ca.rgbBlendOperation = bo(pk.blend >> 11 & 7); ca.sourceAlphaBlendFactor = bf(pk.blend >> 14 & 31); ca.destinationAlphaBlendFactor = bf(pk.blend >> 19 & 31); ca.alphaBlendOperation = bo(pk.blend >> 24 & 7); }
        D.inputPrimitiveTopology = points ? MTLPrimitiveTopologyClassPoint : d.prim <= 3 ? MTLPrimitiveTopologyClassLine : MTLPrimitiveTopologyClassTriangle; NSError *er = nil; pipe = [dev newRenderPipelineStateWithDescriptor:D error:&er]; if (!pipe) { logf_("[metal] pipeline: %s", er.localizedDescription.UTF8String); return INVALIDCALL; }
    }
    [enc setRenderPipelineState:pipe];
    // ---- depth and stencil
    bool z = ds && RS(ZENABLE), sten = ds && RS(STENCIL); u32 zk[16] = {z ? RS(ZFUNC) : 8, z && RS(ZWRITE), sten}; if (sten) { memcpy(zk + 3, &RS(SFAIL), 16); zk[7] = RS(SMASK); zk[8] = RS(SWMASK); if (RS(TWOSIDED)) memcpy(zk + 9, &RS(CCWSFAIL), 16); else memcpy(zk + 9, &RS(SFAIL), 16); }
    auto &dz = dss[bytes(zk)]; if (!dz) {
        MTLDepthStencilDescriptor *D = [MTLDepthStencilDescriptor new]; D.depthCompareFunction = cf(zk[0]); D.depthWriteEnabled = zk[1];
        if (sten) for (int s = 0; s < 2; s++) { static const MTLStencilOperation op[] = {MTLStencilOperationKeep, MTLStencilOperationKeep, MTLStencilOperationZero, MTLStencilOperationReplace, MTLStencilOperationIncrementClamp, MTLStencilOperationDecrementClamp, MTLStencilOperationInvert, MTLStencilOperationIncrementWrap, MTLStencilOperationDecrementWrap}; u32 *v = s ? zk + 9 : zk + 3; MTLStencilDescriptor *S = [MTLStencilDescriptor new]; S.stencilFailureOperation = op[v[0] % 9]; S.depthFailureOperation = op[v[1] % 9]; S.depthStencilPassOperation = op[v[2] % 9]; S.stencilCompareFunction = cf(v[3]); S.readMask = zk[7]; S.writeMask = zk[8]; if (s) D.backFaceStencil = S; else D.frontFaceStencil = S; }
        dz = [dev newDepthStencilStateWithDescriptor:D];
    }
    [enc setDepthStencilState:dz]; if (sten) [enc setStencilReferenceValue:RS(SREF) & 255];
    [enc setFrontFacingWinding:MTLWindingClockwise]; [enc setCullMode:RS(CULLMODE) == 2 ? MTLCullModeFront : RS(CULLMODE) == 3 ? MTLCullModeBack : MTLCullModeNone]; [enc setTriangleFillMode:RS(FILLMODE) == 2 ? MTLTriangleFillModeLines : MTLTriangleFillModeFill];
    Surface *rs_ = as<Surface>(rt0); int W = std::max(1, rt->w >> rs_->level), H = std::max(1, rt->h >> rs_->level); u32 *vw = st.view; [enc setViewport:(MTLViewport){(double)vw[0], (double)vw[1], (double)vw[2], (double)vw[3], F(vw[4]), F(vw[5])}];
    { int l = 0, t = 0, r = W, b = H; if (RS(SCISSOR)) { l = std::max(0, st.scissor[0]); t = std::max(0, st.scissor[1]); r = std::min(W, st.scissor[2]); b = std::min(H, st.scissor[3]); } if (r <= l || b <= t) return OK; [enc setScissorRect:(MTLScissorRect){(NSUInteger)l, (NSUInteger)t, (NSUInteger)(r - l), (NSUInteger)(b - t)}]; }
    if (pk.blend) { float bc[4]; color4(RS(BLENDFACTOR), bc); [enc setBlendColorRed:bc[0] green:bc[1] blue:bc[2] alpha:bc[3]]; } float slope = rsf(SLOPEBIAS); [enc setDepthBias:0 slopeScale:slope clamp:0];
    // ---- constants
    id<MTLBuffer> b; NSUInteger off;
    if (vs && vs->si.nconst) { u8 *p = ring_get(vs->si.nconst * 16, &b, &off); memcpy(p, st.vc, vs->si.nconst * 16); if (vs->si.relative) for (auto &f : vs->si.defs) memcpy(p + 16 * f.reg, f.v, 16); [enc setVertexBuffer:b offset:off atIndex:0]; }
    { VUni u; u.half[0] = 1.f / vw[2]; u.half[1] = -1.f / vw[3]; u.half[2] = rsf(DEPTHBIAS); u.half[3] = 0; memcpy(u.plane, st.plane, sizeof u.plane); if (!vs && planes) planes_to_view(u.plane); memcpy(u.i, st.vi, sizeof u.i); u.b = 0; for (int j = 0; j < 16; j++) u.b |= (st.vb[j] != 0) << j;
      float s = rsf(FOGSTART), e = rsf(FOGEND); u.fog[0] = e; u.fog[1] = e == s ? 1 : 1 / (e - s); u.fog[2] = rsf(FOGDENSITY); u.psize[0] = rsf(PSIZE_); u.psize[1] = rsf(PSIZEMIN); u.psize[2] = std::min(rsf(PSIZEMAX), 256.f); [enc setVertexBytes:&u length:sizeof u atIndex:1]; }
    if (!vs) { FVUni f; memset(&f, 0, sizeof f); fixed_uniforms(f, k); u8 *p = ring_get(sizeof f, &b, &off); memcpy(p, &f, sizeof f); [enc setVertexBuffer:b offset:off atIndex:2]; }
    if (ps && ps->si.nconst) { u32 n = std::min(ps->si.nconst, 224) * 16; if (n <= 4096) [enc setFragmentBytes:st.pc length:n atIndex:0]; }
    { PUni u; memset(&u, 0, sizeof u); color4(RS(FOGCOLOR), u.fogcolor); float s = rsf(FOGSTART), e = rsf(FOGEND); u.fog[0] = e; u.fog[1] = e == s ? 1 : 1 / (e - s); u.fog[2] = rsf(FOGDENSITY); u.ref[0] = RS(ALPHAREF) & 255; color4(RS(TFACTOR), u.factor); for (int j = 0; j < 8; j++) { u.bump[j][0] = F(st.tss[j][7]); u.bump[j][1] = F(st.tss[j][8]); u.bump[j][2] = F(st.tss[j][9]); u.bump[j][3] = F(st.tss[j][10]); u.lum[j][0] = F(st.tss[j][22]); u.lum[j][1] = F(st.tss[j][23]); } memcpy(u.i, st.pi, sizeof u.i); for (int j = 0; j < 16; j++) u.b |= (st.pb[j] != 0) << j; [enc setFragmentBytes:&u length:sizeof u atIndex:1]; }
    for (int j = 0; j < 16; j++) if (want >> j & 1) { int ty = ps && ps->si.type[j] ? ps->si.type[j] : q.tex[j] ? q.tex[j] : 2; Texture *t = st.tex[j] ? as<Texture>(st.tex[j]) : nullptr; [enc setFragmentTexture:t && tex_type(st.tex[j]) == ty && t->view ? seen_as(t, j) : blank(ty) atIndex:j]; [enc setFragmentSamplerState:sampler(j) atIndex:j]; }
    for (int j = 0; j < 4; j++) if (vwant >> j & 1) { int ty = vs->si.type[j]; Texture *t = st.tex[17 + j] ? as<Texture>(st.tex[17 + j]) : nullptr; [enc setVertexTexture:t && tex_type(st.tex[17 + j]) == ty && t->view ? seen_as(t, 17 + j) : blank(ty) atIndex:j]; [enc setVertexSamplerState:sampler(17 + j) atIndex:j]; }
    // ---- vertices
    static id<MTLBuffer> zero; if (!zero) zero = [dev newBufferWithLength:256 options:MTLResourceStorageModeShared]; bool miss = false; u32 seen = 0;
    for (u32 j = 0; j < pk.nat; j++) { if (pk.at[j].method == 255) { miss = true; continue; } int s = pk.at[j].stream; if (seen >> s & 1) continue; seen |= 1 << s; if (d.vb) { [enc setVertexBuffer:d.vb offset:d.voff atIndex:8 + s]; continue; } Buffer *v = as<Buffer>(st.stream[s].buf); if (!v) { [enc setVertexBuffer:zero offset:0 atIndex:8 + s]; continue; } [enc setVertexBuffer:buffer(v) offset:st.stream[s].off atIndex:8 + s]; }
    if (miss) [enc setVertexBuffer:zero offset:0 atIndex:24];
    static const MTLPrimitiveType pt[] = {MTLPrimitiveTypePoint, MTLPrimitiveTypePoint, MTLPrimitiveTypeLine, MTLPrimitiveTypeLineStrip, MTLPrimitiveTypeTriangle, MTLPrimitiveTypeTriangleStrip, MTLPrimitiveTypeTriangle}; u32 n = vertices(d.prim, d.count);
    if (d.prim == 6) {                                       // a fan: as single triangles
        u32 *o = (u32 *)ring_get(12 * d.count, &b, &off); auto ix = [&](u32 i) -> u32 { return !d.indexed ? i : d.wide ? ((const u32 *)d.icpu)[i] : ((const u16 *)d.icpu)[i]; };
        for (u32 j = 0; j < d.count; j++) { o[3 * j] = ix(j + 1); o[3 * j + 1] = ix(j + 2); o[3 * j + 2] = ix(0); }
        [enc drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:3 * d.count indexType:MTLIndexTypeUInt32 indexBuffer:b indexBufferOffset:off instanceCount:1 baseVertex:d.indexed ? d.base : d.start baseInstance:0];
    } else if (d.indexed) [enc drawIndexedPrimitives:pt[d.prim] indexCount:n indexType:d.wide ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16 indexBuffer:d.ib indexBufferOffset:d.ioff instanceCount:1 baseVertex:d.base baseInstance:0];
    else [enc drawPrimitives:pt[d.prim] vertexStart:d.start vertexCount:n];
    return OK;
}

// copies and clears through small pipelines of their own
static const char *BLIT = R"(#include <metal_stdlib>
using namespace metal; struct O { float4 p [[position]]; float2 t; };
vertex O bv(uint i [[vertex_id]], constant float4 *r [[buffer(0)]]) { float2 c = float2(i & 1, i >> 1); O o; o.p = float4(mix(r[0].xy, r[0].zw, c), r[2].x, 1); o.t = mix(r[1].xy, r[1].zw, c); return o; }
fragment float4 bf(O i [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return t.sample(s, i.t); }
fragment float4 bo(O i [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return float4(t.sample(s, i.t).rgb, 1); }
fragment float4 bc(O i [[stage_in]], constant float4 &c [[buffer(0)]]) { return c; }
)";
static id<MTLRenderPipelineState> small_pipe(const char *fn, MTLPixelFormat f, int samples, bool ds, int mask) {
    static id<MTLLibrary> lib; static std::map<std::string, id<MTLRenderPipelineState>> m; if (!lib) { NSError *e = nil; lib = [dev newLibraryWithSource:@(BLIT) options:nil error:&e]; if (!lib) fatal("%s", e.localizedDescription.UTF8String); }
    char k[96]; snprintf(k, sizeof k, "%s %d %d %d %d", fn, (int)f, samples, ds, mask); auto &p = m[k]; if (p) return p; MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new]; d.vertexFunction = [lib newFunctionWithName:@"bv"]; d.fragmentFunction = [lib newFunctionWithName:@(fn)]; d.colorAttachments[0].pixelFormat = f; d.colorAttachments[0].writeMask = mask ? MTLColorWriteMaskAll : MTLColorWriteMaskNone; d.rasterSampleCount = samples; if (ds) d.depthAttachmentPixelFormat = d.stencilAttachmentPixelFormat = MTLPixelFormatDepth32Float_Stencil8; NSError *e = nil; p = [dev newRenderPipelineStateWithDescriptor:d error:&e]; if (!p) fatal("%s", e.localizedDescription.UTF8String); return p;
}
static id<MTLSamplerState> plain(bool linear) { static id<MTLSamplerState> s[2]; if (!s[linear]) { MTLSamplerDescriptor *d = [MTLSamplerDescriptor new]; d.minFilter = d.magFilter = linear ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest; s[linear] = [dev newSamplerStateWithDescriptor:d]; } return s[linear]; }
METHOD(d_Clear) { if (drive_log) fprintf(drive_log, "CLEAR rt=%x fl %u col %x z %g rects %u vp %u,%u %ux%u\n", rt0, a[3], a[4], F(a[5]), a[1], st.view[0], st.view[1], st.view[2], st.view[3]);                                          // this, n, rects, flags, color, z, stencil
    u32 fl = a[3]; Texture *rt = surf_tex(rt0); if (!rt) return INVALIDCALL; Surface *rs_ = as<Surface>(rt0); int W = std::max(1, rt->w >> rs_->level), H = std::max(1, rt->h >> rs_->level); if (!ds0) fl &= 1; float col[4]; color4(a[4], col); u32 *v = st.view;
    bool all = !a[1] && !v[0] && !v[1] && (int)v[2] >= W && (int)v[3] >= H; if (RS(SCISSOR) && (st.scissor[0] > 0 || st.scissor[1] > 0 || st.scissor[2] < W || st.scissor[3] < H)) all = false;
    if (all) { end_pass(); if (fl & 1) { clr.c = true; clr.r = col[0]; clr.g = col[1]; clr.b = col[2]; clr.a = col[3]; } if (fl & 2) { clr.d = true; clr.z = F(a[5]); } if (fl & 4) { clr.s = true; clr.st = a[6] & 255; } begin_pass(); return OK; }
    begin_pass(); Texture *ds = surf_tex(ds0); [enc setRenderPipelineState:small_pipe("bc", rt->f->mtl, rt->samples, ds, fl & 1)]; [enc setCullMode:MTLCullModeNone]; [enc setTriangleFillMode:MTLTriangleFillModeFill]; [enc setDepthBias:0 slopeScale:0 clamp:0]; [enc setViewport:(MTLViewport){0, 0, (double)W, (double)H, 0, 1}]; [enc setFragmentBytes:col length:16 atIndex:0];
    static id<MTLDepthStencilState> zs[4]; int zi = (fl & 2 ? 1 : 0) | (fl & 4 ? 2 : 0); if (!zs[zi]) { MTLDepthStencilDescriptor *D = [MTLDepthStencilDescriptor new]; D.depthCompareFunction = MTLCompareFunctionAlways; D.depthWriteEnabled = zi & 1; if (zi & 2) { MTLStencilDescriptor *S = [MTLStencilDescriptor new]; S.depthStencilPassOperation = MTLStencilOperationReplace; D.frontFaceStencil = D.backFaceStencil = S; } zs[zi] = [dev newDepthStencilStateWithDescriptor:D]; } [enc setDepthStencilState:zs[zi]]; [enc setStencilReferenceValue:a[6] & 255];
    for (u32 k = 0; k < (a[1] ? a[1] : 1); k++) { i32 l = v[0], t = v[1], r = v[0] + v[2], b = v[1] + v[3]; if (a[1]) { const i32 *q = (i32 *)P(a[2] + 16 * k); l = std::max(l, q[0]); t = std::max(t, q[1]); r = std::min(r, q[2]); b = std::min(b, q[3]); } if (RS(SCISSOR)) { l = std::max(l, st.scissor[0]); t = std::max(t, st.scissor[1]); r = std::min(r, st.scissor[2]); b = std::min(b, st.scissor[3]); } l = std::max(l, 0); t = std::max(t, 0); r = std::min(r, W); b = std::min(b, H); if (r <= l || b <= t) continue; [enc setScissorRect:(MTLScissorRect){(NSUInteger)l, (NSUInteger)t, (NSUInteger)(r - l), (NSUInteger)(b - t)}]; float q[12] = {-1, 1, 1, -1, 0, 0, 1, 1, F(a[5])}; [enc setVertexBytes:q length:48 atIndex:0]; [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4]; }
    return OK;
}
static void copy_scaled(id<MTLTexture> s, NSUInteger slice, NSUInteger level, int sw, int sh, const i32 *sr, Texture *t, int face, int lv, const i32 *dr, bool linear) {
    end_pass(); MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor]; auto ca = p.colorAttachments[0]; ca.texture = t->ms ?: t->mtl; ca.slice = face; ca.level = t->ms ? 0 : lv; ca.loadAction = MTLLoadActionLoad; ca.storeAction = t->ms ? MTLStoreActionStoreAndMultisampleResolve : MTLStoreActionStore; if (t->ms) ca.resolveTexture = t->mtl;
    if (s.textureType != MTLTextureType2D || level || slice) s = [s newTextureViewWithPixelFormat:s.pixelFormat textureType:MTLTextureType2D levels:NSMakeRange(level, 1) slices:NSMakeRange(slice, 1)];
    id<MTLRenderCommandEncoder> e = [command() renderCommandEncoderWithDescriptor:p]; float W = std::max(1, t->w >> lv), H = std::max(1, t->h >> lv); float q[12] = {dr[0] / W * 2 - 1, 1 - dr[1] / H * 2, dr[2] / W * 2 - 1, 1 - dr[3] / H * 2, (float)sr[0] / sw, (float)sr[1] / sh, (float)sr[2] / sw, (float)sr[3] / sh}; [e setRenderPipelineState:small_pipe("bf", t->f->mtl, t->samples, false, 1)]; [e setVertexBytes:q length:48 atIndex:0]; [e setFragmentTexture:s atIndex:0]; [e setFragmentSamplerState:plain(linear) atIndex:0]; [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4]; [e endEncoding]; t->used = serial;
}
static void readback(Texture *t, int face, int l, u32 mem) {  // from the GPU into the program's memory, in the texture's own format
    make_mtl(t); upload(t); apply_clears(); end_pass(); Level &v = t->at(face, l); int rows; u32 row; level_size(t->f, v.w, v.h, &row, &rows); u32 gr = t->f->conv ? 4 * v.w : row; id<MTLBuffer> b = [dev newBufferWithLength:gr * rows * v.d options:MTLResourceStorageModeShared];
    id<MTLBlitCommandEncoder> e = [command() blitCommandEncoder]; [e copyFromTexture:t->mtl sourceSlice:face sourceLevel:l sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(v.w, v.h, v.d) toBuffer:b destinationOffset:0 destinationBytesPerRow:gr destinationBytesPerImage:gr * rows]; [e endEncoding]; flush(true);
    const u8 *s = (const u8 *)b.contents; if (!t->f->conv) memcpy(M + mem, s, gr * rows * v.d); else for (int y = 0; y < v.h; y++) for (int x = 0; x < v.w; x++) { u32 p = ((u32 *)(s + gr * y))[x]; u8 *o = M + mem + v.row * y; u32 A = p >> 24, R = p >> 16 & 255, Gn = p >> 8 & 255, B = p & 255; if (t->f->conv == 1) ((u16 *)o)[x] = (R >> 3) << 11 | (Gn >> 2) << 5 | B >> 3; else if (t->f->conv <= 3) ((u16 *)o)[x] = (A >> 7) << 15 | (R >> 3) << 10 | (Gn >> 3) << 5 | B >> 3; else if (t->f->conv == 4) ((u16 *)o)[x] = (A >> 4) << 12 | (R >> 4) << 8 | (Gn >> 4) << 4 | B >> 4; else { o[3 * x] = B; o[3 * x + 1] = Gn; o[3 * x + 2] = R; } }
}

// ---------------------------------------------------------------- methods every object has
METHOD(o_QI) { w32(a[2], a[0]); Object *o = obj_(a[0]); o->refs++; w32(a[0] + 4, o->refs); return OK; }
static u32 addref(u32 g) { Object *o = obj_(g); o->refs++; w32(g + 4, o->refs); return o->refs; }
static u32 release(u32 g) { Object *o = obj_(g); if (!o || o->refs <= 0) return 0; int n = --o->refs; w32(g + 4, n); if (!n && o->kind != KD3D && o->kind != KDEVICE) maybe_free(o); return n; }
METHOD(o_AddRef) { return addref(a[0]); }
METHOD(o_Release) { return release(a[0]); }
METHOD(o_GetDevice) { w32(a[1], dev_guest); addref(dev_guest); return OK; }
METHOD(o_SetPriv) { Object *o = obj_(a[0]); u8 *d = (u8 *)P(a[2]); o->priv[std::string(S(a[1]), 16)] = vector<u8>(d, d + a[3]); return OK; }
METHOD(o_GetPriv) { Object *o = obj_(a[0]); auto i = o->priv.find(std::string(S(a[1]), 16)); if (i == o->priv.end()) return NOTFOUND; u32 n = (u32)i->second.size(), h = r32(a[3]); w32(a[3], n); if (!a[2]) return OK; if (h < n) return 0x887600ea; memcpy(P(a[2]), i->second.data(), n); return OK; }
METHOD(o_FreePriv) { return obj_(a[0])->priv.erase(std::string(S(a[1]), 16)) ? OK : NOTFOUND; }
METHOD(o_zero) { return 0; }
METHOD(o_bad) { return INVALIDCALL; }

// ---------------------------------------------------------------- textures and surfaces
static u32 surface(Texture *t, int face, int l, Kind k = KSURFACE) {
    Level &v = t->at(face, l); if (v.surf) { addref(v.surf); return v.surf; }
    Surface *s = new Surface; s->t = t; s->face = face; s->level = l; u32 g = publish(s, k); v.surf = g; if (!t->solo) hold(t); return g;
}
struct SurfaceDtor {};
METHOD(s_Release) {                                          // a surface of a texture stays with it; one of its own takes its picture along
    Surface *s = as<Surface>(a[0]); if (!s || s->refs <= 0) return 0; int n = --s->refs; w32(a[0] + 4, n);
    if (!n && !s->binds) { Texture *t = s->t; t->at(s->face, s->level).surf = 0; bool solo = t->solo; maybe_free(s); if (solo) delete t; else drop(t); }
    return n;
}
static void unbind_surface(u32 g) { Surface *s = as<Surface>(g); if (!s) return; s->binds--; if (!s->binds && s->refs <= 0) { Texture *t = s->t; t->at(s->face, s->level).surf = 0; bool solo = t->solo; maybe_free(s); if (solo) delete t; else drop(t); } }
static u32 solo_surface(int w, int h, u32 format, u32 usage, u32 pool, int samples, u32 out) { Texture *t = new_texture(w, h, 1, 1, usage, format, pool, 1, KTEXTURE, samples); if (!t) return INVALIDCALL; t->solo = true; w32(out, surface(t, 0, 0)); return OK; }
static int msaa(u32 t, u32 q) { if (t == 1) t = q >= 3 ? 8 : 4; int n = t >= 8 ? 8 : t >= 4 ? 4 : t >= 2 ? 2 : 1; while (n > 1 && ![dev supportsTextureSampleCount:n]) n /= 2; return n; }
METHOD(t_GetPriority) { return 0; }
METHOD(t_GetType) { Kind k = obj_(a[0])->kind; return k == KTEXTURE ? 3 : k == KVOLUME ? 4 : k == KCUBE ? 5 : k == KVB ? 6 : k == KIB ? 7 : 1; }
METHOD(t_GetLevelCount) { return as<Texture>(a[0])->autogen ? 1 : as<Texture>(a[0])->levels; }
static void desc(Texture *t, int l, u32 p, bool vol) { Level &v = t->at(0, l); w32(p, t->format); w32(p + 4, vol ? 2 : 1); w32(p + 8, t->usage); w32(p + 12, t->pool); if (vol) { w32(p + 16, v.w); w32(p + 20, v.h); w32(p + 24, v.d); } else { w32(p + 16, t->samples > 1 ? t->samples : 0); w32(p + 20, 0); w32(p + 24, v.w); w32(p + 28, v.h); } }
METHOD(t_GetLevelDesc) { Texture *t = as<Texture>(a[0]); if ((int)a[1] >= t->levels) return INVALIDCALL; desc(t, a[1], a[2], t->kind == KVOLUME); return OK; }
METHOD(t_GetSurfaceLevel) { Texture *t = as<Texture>(a[0]); if ((int)a[1] >= t->levels) return INVALIDCALL; w32(a[2], surface(t, 0, a[1])); return OK; }
METHOD(t_GetVolumeLevel) { Texture *t = as<Texture>(a[0]); if ((int)a[1] >= t->levels) return INVALIDCALL; w32(a[2], surface(t, 0, a[1], KVOLLEVEL)); return OK; }
METHOD(t_GetCubeSurface) { Texture *t = as<Texture>(a[0]); if ((int)a[2] >= t->levels || a[1] > 5) return INVALIDCALL; w32(a[3], surface(t, a[1], a[2])); return OK; }
static u32 lock_rect(Texture *t, int face, int l, u32 out, u32 rect, u32 flags) {
    if (l >= t->levels) return INVALIDCALL; Level &v = t->at(face, l); if (t->ds) { u32 m = level_mem(t, face, l); w32(out, v.row); w32(out + 4, m); return OK; }
    bool fresh = !v.mem; u32 m = level_mem(t, face, l); if (t->rt || (fresh && t->mtl && !(flags & 0x2000))) readback(t, face, l, m);
    v.lock = 1 | (flags & 0x10 ? 2 : 0); u32 at = m; if (rect) { const i32 *r = (i32 *)P(rect); at += r[1] / t->f->block * v.row + r[0] / t->f->block * t->f->bytes; } w32(out, v.row); w32(out + 4, at); return OK;
}
static void dirty(Texture *t, int face, int l) { t->at(face, l).dirty = true; t->any = true; }
static u32 unlock_rect(Texture *t, int face, int l) { if (l >= t->levels) return INVALIDCALL; Level &v = t->at(face, l); if (v.lock && !(v.lock & 2) && !t->ds) dirty(t, face, l); v.lock = 0; return OK; }
METHOD(t_LockRect) { return lock_rect(as<Texture>(a[0]), 0, a[1], a[2], a[3], a[4]); }
METHOD(t_UnlockRect) { return unlock_rect(as<Texture>(a[0]), 0, a[1]); }
METHOD(t_CubeLock) { return lock_rect(as<Texture>(a[0]), a[1], a[2], a[3], a[4], a[5]); }
METHOD(t_CubeUnlock) { return unlock_rect(as<Texture>(a[0]), a[1], a[2]); }
static u32 lock_box(Texture *t, int l, u32 out, u32 box, u32 flags) { if (l >= t->levels) return INVALIDCALL; Level &v = t->at(0, l); u32 m = level_mem(t, 0, l); v.lock = 1 | (flags & 0x10 ? 2 : 0); w32(out, v.row); w32(out + 4, v.slice); if (box) m += r32(box + 16) * v.slice + r32(box + 4) / t->f->block * v.row + r32(box) / t->f->block * t->f->bytes; w32(out + 8, m); return OK; }
METHOD(t_LockBox) { return lock_box(as<Texture>(a[0]), a[1], a[2], a[3], a[4]); }
METHOD(s_LockBox) { Surface *s = as<Surface>(a[0]); return lock_box(s->t, s->level, a[1], a[2], a[3]); }
METHOD(s_GetContainer) { Surface *s = as<Surface>(a[0]); if (s->t->solo) { w32(a[2], dev_guest); addref(dev_guest); } else { w32(a[2], s->t->guest); addref(s->t->guest); } return OK; }
METHOD(s_GetDesc) { Surface *s = as<Surface>(a[0]); desc(s->t, s->level, a[1], s->kind == KVOLLEVEL); return OK; }
METHOD(s_LockRect) { Surface *s = as<Surface>(a[0]); return lock_rect(s->t, s->face, s->level, a[1], a[2], a[3]); }
METHOD(s_UnlockRect) { Surface *s = as<Surface>(a[0]); return unlock_rect(s->t, s->face, s->level); }
METHOD(s_GetDC) { logf_("[d3d] GetDC on a surface"); return INVALIDCALL; }

// ---------------------------------------------------------------- buffers
METHOD(b_Lock) { Buffer *b = as<Buffer>(a[0]); b->l_off = a[1]; b->l_size = a[2] ? a[2] : b->size - a[1]; b->l_flags = a[4]; if (b->l_off + b->l_size > b->size) b->l_size = b->size - std::min(b->l_off, b->size); b->lock++; w32(a[3], b->mem + a[1]); return OK; }
METHOD(b_Unlock) {
    Buffer *b = as<Buffer>(a[0]); if (!b->lock) return OK; b->lock--; if (b->l_flags & 0x10) return OK; u32 lo = b->l_off, hi = lo + b->l_size;
    if (b->l_flags & 0x1000 && b->mtl && b->hi <= b->lo) { memcpy((u8 *)b->mtl.contents + lo, M + b->mem + lo, hi - lo); return OK; }
    if (b->hi <= b->lo) b->lo = lo, b->hi = hi; else b->lo = std::min(b->lo, lo), b->hi = std::max(b->hi, hi); return OK;
}
METHOD(b_GetDesc) { Buffer *b = as<Buffer>(a[0]); u32 p = a[1]; w32(p, b->kind == KIB ? b->format : 100); w32(p + 4, b->kind == KIB ? 7 : 6); w32(p + 8, b->usage); w32(p + 12, b->pool); w32(p + 16, b->size); if (b->kind == KVB) w32(p + 20, b->fvf); return OK; }
METHOD(v_GetDeclaration) { Decl *d = as<Decl>(a[0]); if (a[1]) { memcpy(P(a[1]), d->e.data(), d->e.size() * 8); u32 e = a[1] + 8 * (u32)d->e.size(); w32(e, 0xff); w32(e + 4, 17); } w32(a[2], (u32)d->e.size() + 1); return OK; }
METHOD(h_GetFunction) { Shader *s = as<Shader>(a[0]); u32 n = (u32)s->code.size() * 4; if (a[1]) memcpy(P(a[1]), s->code.data(), n); w32(a[2], n); return OK; }
METHOD(k_Capture) { Block *b = as<Block>(a[0]); for (size_t j = 0; j < b->it.size(); j++) { u32 n; void *p = slot(b->it[j].kind, b->it[j].idx, &n); if (holds(b->it[j].kind)) { hold(obj_(*(u32 *)p)); drop(obj_(*(u32 *)b->data[j].data())); } memcpy(b->data[j].data(), p, n); } return OK; }
METHOD(k_Apply) { Block *b = as<Block>(a[0]); for (size_t j = 0; j < b->it.size(); j++) set_state(b->it[j].kind, b->it[j].idx, b->data[j].data()); return OK; }
METHOD(k_Release) { Block *b = as<Block>(a[0]); int n = --b->refs; if (!n) { for (size_t j = 0; j < b->it.size(); j++) if (holds(b->it[j].kind)) drop(obj_(*(u32 *)b->data[j].data())); maybe_free(b); } return n; }
METHOD(q_GetType) { return as<Query>(a[0])->type; }
METHOD(q_GetDataSize) { return as<Query>(a[0])->type == 8 ? 4 : 4; }
METHOD(q_GetData) { if (a[1] && a[2] >= 4) w32(a[1], as<Query>(a[0])->type == 9 ? 100000 : 1); return OK; }

// ---------------------------------------------------------------- the device
static u32 last_error_once(const char *w) { if (!logged(w)) logf_("[d3d] %s is not there", w); return INVALIDCALL; }
METHOD(d_TestCoop) { return OK; }
METHOD(d_TexMem) { return 512u << 20; }
METHOD(d_GetD3D) { w32(a[1], d3d_guest); addref(d3d_guest); return OK; }
bool d3d_sm3;                                                // shader model 3 is offered only to an add-on: the games choose their looks by it
static void caps(u32 p) {
    memset(P(p), 0, 304); u32 v[] = {1, 0, 0x20000, 0x60020000, 0x3a0, 0x8000000f, 1, 0x1bbef0, 0x20ff2, 0xf732191, 0xff, 0x3fff, 0x3fff, 0xff, 0x84208, 0x1ec45, 0x7030700, 0x7030700, 0x7030700, 0x3f, 0x3f, 0x1f, 4096, 4096, 512, 8192, 4096, 16, FB(1e10f), FB(-1e8f), FB(-1e8f), FB(1e8f), FB(1e8f), 0, 0x1ff, 0x100008, 0x3feffff, 8, 8, 0x13b, 8, 6, 4, 0, FB(256.f), 0xffffff, 0xffffff, 16, 255, 0xfffe0200, 256, 0xffff0200, FB(8.f), 0x11, 0, 0, 0, 0, 1, 0x33f, 1, 0x3000300, 0, 0, 12, 1, 0, 0, 12, 0, 96, 0, 65535, 0, 0, 0};
    if (d3d_sm3) { v[49] = 0xfffe0300; v[51] = 0xffff0300; static const u32 w[] = {1, 24, 32, 4, 0x1f, 24, 32, 4, 512, 0x3030300, 65535, 65535, 32768, 32768}; memcpy(v + 62, w, sizeof w); }
    memcpy(P(p), v, sizeof v);
}
METHOD(d_GetCaps) { caps(a[1]); return OK; }
static void mode_out(u32 p, int w, int h) { w32(p, w); w32(p + 4, h); w32(p + 8, 60); w32(p + 12, 22); }
METHOD(d_GetDisplayMode) { int w, h; mac_screen(&w, &h); if (pp[0] && !pp[8]) w = pp[0], h = pp[1]; mode_out(a[2], w, h); return OK; }
METHOD(d_GetCreation) { w32(a[1], 0); w32(a[1] + 4, 1); w32(a[1] + 8, main_window()); w32(a[1] + 12, 0x40); return OK; }
METHOD(d_SetCursorProps) {
    Surface *s = as<Surface>(a[3]); if (!s) return INVALIDCALL; Level &v = s->t->at(s->face, s->level); u32 m = level_mem(s->t, s->face, s->level); vector<u8> px(v.w * v.h * 4);
    for (int y = 0; y < v.h; y++) for (int x = 0; x < v.w; x++) { u32 q = r32(m + v.row * y + 4 * x); u8 *o = &px[4 * (y * v.w + x)]; o[0] = q >> 16; o[1] = q >> 8; o[2] = q; o[3] = q >> 24; } mac_cursor(px.data(), v.w, v.h, a[1], a[2]); return OK;
}
METHOD(d_ShowCursor) { static bool on; bool o = on; on = a[1]; if (!on) mac_cursor(nullptr, 0, 0, 0, 0); return o; }
METHOD(d_SetCursorPos) { return 0; }

static void bind_rt(u32 s) { u32 o = rt0; if (s == o) return; if (clr.c || clr.d || clr.s) begin_pass(); hold(obj_(s)); rt0 = s; if (o) unbind_surface(o); }
static void bind_ds(u32 s) { u32 o = ds0; if (s == o) return; if (clr.c || clr.d || clr.s) begin_pass(); hold(obj_(s)); ds0 = s; if (o) unbind_surface(o); }
static void full_view() { Surface *s = as<Surface>(rt0); u32 v[6] = {0, 0, (u32)std::max(1, s->t->w >> s->level), (u32)std::max(1, s->t->h >> s->level), 0, FB(1.f)}; memcpy(st.view, v, 24); i32 r[4] = {0, 0, (i32)v[2], (i32)v[3]}; memcpy(st.scissor, r, 16); }
static void defaults() {
    for (int k = 0; k < 16; k++) { set1(S_TEX, k, 0); Stream z = {0, 0, 0, 1}; set_state(S_STREAM, k, &z); } set1(S_INDEX, 0, 0); set1(S_DECL, 0, 0); set1(S_VS, 0, 0); set1(S_PS, 0, 0); memset(&st, 0, sizeof st);
    u32 d[][2] = {{7, 1}, {8, 3}, {9, 2}, {14, 1}, {19, 2}, {20, 1}, {22, 3}, {23, 4}, {25, 8}, {37, FB(1.f)}, {38, FB(1.f)}, {53, 1}, {54, 1}, {55, 1}, {56, 8}, {58, INVALID}, {59, INVALID}, {60, INVALID}, {136, 1}, {137, 1}, {141, 1}, {142, 1}, {145, 1}, {146, 2}, {154, FB(1.f)}, {155, FB(1.f)}, {158, FB(1.f)}, {161, 1}, {162, INVALID}, {166, FB(256.f)}, {168, 15}, {171, 1}, {172, 3}, {173, 1}, {178, FB(1.f)}, {179, FB(1.f)}, {186, 1}, {187, 1}, {188, 1}, {189, 8}, {190, 15}, {191, 15}, {192, 15}, {193, INVALID}, {207, 2}, {208, 1}, {209, 1}};
    for (auto &x : d) st.rs[x[0]] = x[1]; st.rs[7] = pp[9] ? 1 : 0;
    for (int k = 0; k < 8; k++) { u32 *t = st.tss[k]; t[1] = k ? 1 : 4; t[2] = 2; t[3] = 1; t[4] = k ? 1 : 2; t[5] = 2; t[6] = 1; t[11] = k; t[26] = t[27] = 1; t[28] = 1; }
    for (int k = 0; k < 21; k++) { u32 *s = st.samp[k]; s[1] = s[2] = s[3] = 1; s[5] = s[6] = 1; s[10] = 1; } for (auto &m : st.x) { memset(m, 0, 64); m[0] = m[5] = m[10] = m[15] = 1; } for (auto &s : st.stream) s.freq = 1; lamps.clear(); lamps_on.clear();
}
static void make_back() {
    if (!pp[0] || !pp[1]) { int w, h; win_size(&w, &h); if (!pp[0]) pp[0] = w; if (!pp[1]) pp[1] = h; } if (!pp[2]) pp[2] = 22; int ms = msaa(pp[4], pp[5]); static int force = env("CIV_MSAA") ? atoi(env("CIV_MSAA")) : 0; if (force) ms = msaa(force, 0);
    if (!pp[8]) show_main();
    logf_("[d3d] picture %ux%u format %u, %dx samples, %s, depth %u, interval %x", pp[0], pp[1], pp[2], ms, pp[8] ? "window" : "full screen", pp[10], pp[13]);
    Texture *t = new_texture(pp[0], pp[1], 1, 1, 1, pp[2], 0, 1, KTEXTURE, ms); if (!t) fatal("Direct3D: picture format %u", pp[2]); t->solo = true; back = surface(t, 0, 0); hold(obj_(back)); bind_rt(back);
    if (pp[9]) { u32 o = galloc(4); solo_surface(pp[0], pp[1], pp[10], 2, 0, ms, o); autods = r32(o); gfree(o); hold(obj_(autods)); bind_ds(autods); } else bind_ds(0); mac_mode(pp[0], pp[1]);
    clr.c = clr.d = clr.s = true; clr.r = clr.g = clr.b = 0; clr.a = 1; clr.z = 1; clr.st = 0; if (!ds0) clr.d = clr.s = false; begin_pass(); full_view();
}
METHOD(d_Reset) {
    end_pass(); flush(true); u32 n[14]; memcpy(n, P(a[1]), 56); bind_ds(0); u32 b = back, d = autods; back = autods = 0; if (rt0) { unbind_surface(rt0); rt0 = 0; } if (b) { as<Surface>(b)->refs = 0; unbind_surface(b); } if (d) { as<Surface>(d)->refs = 0; unbind_surface(d); }
    memcpy(pp, n, 56); defaults(); make_back(); memcpy(P(a[1]), pp, 56); return OK;
}
static double t_last; static u32 fps_n;
static void shot(const char *path) { Texture *t = surf_tex(back); u32 m = galloc(4 * t->w * t->h + 16); readback(t, 0, 0, m); NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL pixelsWide:t->w pixelsHigh:t->h bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:4 * t->w bitsPerPixel:32]; u8 *o = r.bitmapData; for (int k = 0; k < t->w * t->h; k++) { u32 v = r32(m + 4 * k); o[4 * k] = v >> 16; o[4 * k + 1] = v >> 8; o[4 * k + 2] = v; o[4 * k + 3] = 255; } [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:@(path) atomically:YES]; gfree(m); }
METHOD(d_Present) {
    if (clr.c || clr.d || clr.s) begin_pass(); end_pass(); frame_no++; if (drive_log) { fclose(drive_log); drive_log = nullptr; drive_want = 0; } if (drive_want == 1) { shot(drive_shot); drive_want = 0; } if (drive_want == 2) { drive_log = fopen(drive_shot, "w"); for (auto o : objects) if (o && (o->kind == KVS || o->kind == KPS)) { Shader *h = (Shader *)o; fprintf(drive_log, "shader %x %s\n%s\n", o->guest, h->kind == KVS ? "vs" : "ps", (h->kind == KVS ? shader_vertex(h->code.data(), h->si, VKey{}) : shader_pixel(h->code.data(), h->si, PKey{})).c_str()); } }
    static const char *sd = env("CIV_SHOTS"); static double t0 = now_ns() / 1e9, next = 0; if (sd) { static double every = env("CIV_EVERY") ? atof(env("CIV_EVERY")) : 2; double t = now_ns() / 1e9 - t0; if (t >= next) { char p[1200]; snprintf(p, sizeof p, "%s/%04d.png", sd, (int)(t * 10)); shot(p); next = t + every; } }
    static const char *st_ = env("CIV_STATS"); if (st_) { double t = now_ns() / 1e9; fps_n++; if (t - t_last > 2) { logf_("[frames] %.1f a second, %d draws and %u passes in the last", fps_n / (t - t_last), draws, passes); t_last = t; fps_n = 0; } } draws = 0; passes = 0;
    CAMetalLayer *l = (__bridge CAMetalLayer *)mac_layer(); Texture *t = surf_tex(back); __block id<CAMetalDrawable> dr = nil;
    @autoreleasepool {
        static int sync = -1; int want = pp[13] != 0x80000000; if (env("CIV_NOSYNC")) want = 0; if (want != sync) { sync = want; l.displaySyncEnabled = want; }
        UNLOCKED(dispatch_semaphore_wait(frames, DISPATCH_TIME_FOREVER); if (!mac_seen()) { static bool b = env("CIV_BENCH") != nullptr; if (!b) usleep(12000); } else if (l.drawableSize.width > 0) dr = [l nextDrawable]);      // hidden: the game goes on, without waiting for a picture
        if (dr) {
            MTLRenderPassDescriptor *p = [MTLRenderPassDescriptor renderPassDescriptor]; p.colorAttachments[0].texture = dr.texture; p.colorAttachments[0].loadAction = MTLLoadActionClear; p.colorAttachments[0].storeAction = MTLStoreActionStore; id<MTLRenderCommandEncoder> e = [command() renderCommandEncoderWithDescriptor:p]; double x, y, w, h; mac_picture(&x, &y, &w, &h); float q[12] = {(float)(x * 2 - 1), (float)(1 - y * 2), (float)((x + w) * 2 - 1), (float)(1 - (y + h) * 2), 0, 0, 1, 1};
            [e setRenderPipelineState:small_pipe("bo", dr.texture.pixelFormat, 1, false, 1)]; [e setVertexBytes:q length:48 atIndex:0]; [e setFragmentTexture:t->mtl atIndex:0]; double k = dr.texture.width * w / t->w; [e setFragmentSamplerState:plain(k != floor(k)) atIndex:0]; [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4]; [e endEncoding]; [cmd presentDrawable:dr];
        }
        command(); dispatch_semaphore_t s = frames; [cmd addCompletedHandler:^(id<MTLCommandBuffer> b) { dispatch_semaphore_signal(s); }]; flush();
    }
    return OK;
}
METHOD(d_GetBackBuffer) { w32(a[4], back); addref(back); return OK; }
METHOD(d_CreateTexture) { Texture *t = new_texture(a[1], a[2], 1, a[3], a[4], a[5], a[6], 1, KTEXTURE); if (!t) return INVALIDCALL; w32(a[7], publish(t, KTEXTURE)); return OK; }
METHOD(d_CreateVolume) { Texture *t = new_texture(a[1], a[2], a[3], a[4], a[5], a[6], a[7], 1, KVOLUME); if (!t) return INVALIDCALL; w32(a[8], publish(t, KVOLUME)); return OK; }
METHOD(d_CreateCube) { Texture *t = new_texture(a[1], a[1], 1, a[2], a[3], a[4], a[5], 6, KCUBE); if (!t) return INVALIDCALL; w32(a[6], publish(t, KCUBE)); return OK; }
static u32 new_buffer(Kind k, u32 size, u32 usage, u32 fvf, u32 fmt, u32 pool, u32 out) { Buffer *b = new Buffer; b->size = size; b->usage = usage; b->fvf = fvf; b->format = fmt; b->pool = pool; b->mem = galloc(size + 16); if (!b->mem) fatal("out of memory for vertices"); b->hi = size; w32(out, publish(b, k)); return OK; }
METHOD(d_CreateVB) { return new_buffer(KVB, a[1], a[2], a[3], 100, a[4], a[5]); }
METHOD(d_CreateIB) { return new_buffer(KIB, a[1], a[2], 0, a[3], a[4], a[5]); }
METHOD(d_CreateRT) { return solo_surface(a[1], a[2], a[3], 1, 0, msaa(a[4], a[5]), a[7]); }
METHOD(d_CreateDS) { return solo_surface(a[1], a[2], a[3], 2, 0, msaa(a[4], a[5]), a[7]); }
METHOD(d_CreateOffscreen) { return solo_surface(a[1], a[2], a[3], 0, a[4], 1, a[5]); }
static void cpu_copy(Texture *s, int sf, int sl, const i32 *r, Texture *d, int df, int dl, int dx, int dy) {
    Level &x = s->at(sf, sl), &y = d->at(df, dl); u32 m = level_mem(s, sf, sl); if (d->mtl && !y.mem && !d->rt && d->pool == 0) { u32 q = level_mem(d, df, dl); (void)q; } u32 o = level_mem(d, df, dl); i32 all[4] = {0, 0, x.w, x.h}; if (!r) r = all; int B = s->f->block; int w = std::min((int)r[2], x.w) - r[0], h = std::min((int)r[3], x.h) - r[1]; w = std::min(w, y.w - dx + (B - 1)); h = std::min(h, y.h - dy + (B - 1));
    for (int j = 0; j < (h + B - 1) / B; j++) memcpy(M + o + (dy / B + j) * y.row + dx / B * s->f->bytes, M + m + (r[1] / B + j) * x.row + r[0] / B * s->f->bytes, (w + B - 1) / B * s->f->bytes); dirty(d, df, dl);
}
METHOD(d_UpdateSurface) { Surface *s = as<Surface>(a[1]), *d = as<Surface>(a[3]); const i32 *p = (i32 *)P(a[4]); cpu_copy(s->t, s->face, s->level, (i32 *)P(a[2]), d->t, d->face, d->level, p ? p[0] : 0, p ? p[1] : 0); return OK; }
METHOD(d_UpdateTexture) { Texture *s = as<Texture>(a[1]), *d = as<Texture>(a[2]); int sk = 0; while (sk < s->levels - 1 && s->at(0, sk).w > d->w) sk++; for (int f = 0; f < d->faces; f++) for (int l = 0; l < d->levels && l + sk < s->levels; l++) if (s->kind == KVOLUME) { memcpy(M + level_mem(d, f, l), M + level_mem(s, f, l + sk), d->at(f, l).slice * d->at(f, l).d); dirty(d, f, l); } else cpu_copy(s, f, l + sk, nullptr, d, f, l, 0, 0); return OK; }
METHOD(d_GetRTData) { Surface *s = as<Surface>(a[1]), *d = as<Surface>(a[2]); u32 m = level_mem(d->t, d->face, d->level); if (s->t->format == d->t->format || (s->t->f->mtl == d->t->f->mtl && s->t->f->conv == d->t->f->conv)) readback(s->t, s->face, s->level, m); else return last_error_once("GetRenderTargetData between formats"); dirty(d->t, d->face, d->level); return OK; }
METHOD(d_GetFront) { Surface *d = as<Surface>(a[2]); Texture *s = surf_tex(back); if (d->t->w < s->w || d->t->h < s->h) return INVALIDCALL; u32 t = galloc(4 * s->w * s->h + 16), m = level_mem(d->t, 0, 0); readback(s, 0, 0, t); for (int y = 0; y < s->h; y++) memcpy(M + m + d->t->at(0, 0).row * y, M + t + 4 * s->w * y, 4 * s->w); gfree(t); return OK; }
METHOD(d_StretchRect) { if (drive_log) { Surface *s = as<Surface>(a[1]), *d = as<Surface>(a[3]); fprintf(drive_log, "STRETCH %x(%x s%d) -> %x(%x)\n", a[1], s ? s->t->guest : 0, s ? s->t->samples : 0, a[3], d ? d->t->guest : 0); }
    Surface *s = as<Surface>(a[1]), *d = as<Surface>(a[3]); if (!s || !d) return INVALIDCALL; if (s->t->ds || d->t->ds) return OK; if (clr.c || clr.d || clr.s) begin_pass(); end_pass(); make_mtl(s->t); make_mtl(d->t); upload(s->t); upload(d->t); Level &x = s->t->at(s->face, s->level), &y = d->t->at(d->face, d->level); i32 A[4] = {0, 0, x.w, x.h}, B[4] = {0, 0, y.w, y.h}; if (a[2]) memcpy(A, P(a[2]), 16); if (a[4]) memcpy(B, P(a[4]), 16);
    if (A[2] - A[0] == B[2] - B[0] && A[3] - A[1] == B[3] - B[1] && s->t->f->mtl == d->t->f->mtl && !d->t->ms) { id<MTLBlitCommandEncoder> e = [command() blitCommandEncoder]; [e copyFromTexture:s->t->mtl sourceSlice:s->face sourceLevel:s->level sourceOrigin:MTLOriginMake(A[0], A[1], 0) sourceSize:MTLSizeMake(A[2] - A[0], A[3] - A[1], 1) toTexture:d->t->mtl destinationSlice:d->face destinationLevel:d->level destinationOrigin:MTLOriginMake(B[0], B[1], 0)]; [e endEncoding]; s->t->used = d->t->used = serial; }
    else if (d->t->rt) copy_scaled(s->t->mtl, s->face, s->level, x.w, x.h, A, d->t, d->face, d->level, B, a[5] == 2); else return last_error_once("StretchRect onto a plain surface"); return OK;
}
METHOD(d_ColorFill) { Surface *s = as<Surface>(a[1]); if (!s->t->rt) { Level &v = s->t->at(s->face, s->level); if (s->t->f->bytes != 4) return OK; u32 m = level_mem(s->t, s->face, s->level); i32 r[4] = {0, 0, v.w, v.h}; if (a[2]) memcpy(r, P(a[2]), 16); for (int y = r[1]; y < r[3]; y++) for (int x = r[0]; x < r[2]; x++) w32(m + v.row * y + 4 * x, a[3]); dirty(s->t, s->face, s->level); return OK; } u32 o = rt0, z = ds0; hold(obj_(o)); hold(obj_(z)); u32 vw[6]; memcpy(vw, st.view, 24); i32 sc[4]; memcpy(sc, st.scissor, 16); u32 se = RS(SCISSOR); st.rs[SCISSOR] = 0; bind_ds(0); bind_rt(a[1]); full_view(); u32 q[7] = {a[0], a[2] ? 1u : 0u, a[2], 1, a[3], 0, 0}; d_Clear(c, q); bind_rt(o); bind_ds(z); unbind_surface(o); unbind_surface(z); memcpy(st.view, vw, 24); memcpy(st.scissor, sc, 16); st.rs[SCISSOR] = se; return OK; }
METHOD(d_SetRT) { if (a[1]) return a[2] ? INVALIDCALL : OK; if (!a[2]) return INVALIDCALL; bind_rt(a[2]); full_view(); return OK; }
METHOD(d_GetRT) { if (a[1]) { w32(a[2], 0); return NOTFOUND; } w32(a[2], rt0); if (rt0) addref(rt0); return OK; }
METHOD(d_SetDS) { bind_ds(a[1]); return OK; }
METHOD(d_GetDS) { w32(a[1], ds0); if (!ds0) return NOTFOUND; addref(ds0); return OK; }
METHOD(d_Scene) { return OK; }
static int xf(u32 t) { return t < 264 ? t : t < 512 ? 256 + (t - 256) % 8 : 0; }
METHOD(d_SetTransform) { if (a[1] >= 260) { if (!logged("world")) logf_("[d3d] world matrix %u", a[1] - 256); return OK; } if (a[1] <= 3) { float *m = (float *)P(a[2]); for (int k = 0; k < 16; k++) if (m[k] != m[k]) { static int n; if (n++ < 2) { logf_("[d3d] transform %u has no number:", a[1]); for (int j = 0; j < 16; j += 4) logf_("   %g %g %g %g", m[j], m[j + 1], m[j + 2], m[j + 3]); backtrace_guest(c); } break; } } set_state(S_X, xf(a[1]), P(a[2])); return OK; }
METHOD(d_GetTransform) { memcpy(P(a[2]), st.x[xf(a[1])], 64); return OK; }
METHOD(d_MulTransform) { float o[16]; mul((float *)P(a[2]), st.x[xf(a[1])], o); set_state(S_X, xf(a[1]), o); return OK; }
METHOD(d_SetViewport) { set_state(S_VIEW, 0, P(a[1])); return OK; }
METHOD(d_GetViewport) { memcpy(P(a[1]), st.view, 24); return OK; }
METHOD(d_SetMaterial) { set_state(S_MAT, 0, P(a[1])); return OK; }
METHOD(d_GetMaterial) { memcpy(P(a[1]), st.mat, 68); return OK; }
METHOD(d_SetLight) { set_state(S_LIGHT, a[1], P(a[2])); return OK; }
METHOD(d_GetLight) { auto f = lamps.find(a[1]); if (f == lamps.end()) return INVALIDCALL; memcpy(P(a[2]), &f->second.l, 104); return OK; }
METHOD(d_LightEnable) { set1(S_LIGHTON, a[1], a[2] != 0); return OK; }
METHOD(d_GetLightEnable) { w32(a[2], lamps_on.count(a[1]) ? 128 : 0); return OK; }
METHOD(d_SetClipPlane) { if (a[1] < 6) set_state(S_PLANE, a[1], P(a[2])); return OK; }
METHOD(d_GetClipPlane) { if (a[1] < 6) memcpy(P(a[2]), st.plane[a[1]], 16); return OK; }
METHOD(d_SetRS) { if (a[1] < 256) set1(S_RS, a[1], a[2]); return OK; }
METHOD(d_GetRS) { if (a[1] < 256) w32(a[2], st.rs[a[1]]); return OK; }
METHOD(d_CreateBlock) {
    Block *b = new Block; auto ad = [&](int k, int i) { u32 n; u8 *p = (u8 *)slot(k, i, &n); if (holds(k)) hold(obj_(*(u32 *)p)); b->it.push_back({u16(k), u32(i)}); b->data.emplace_back(p, p + n); }; bool px = a[1] != 3, vx = a[1] != 2, all = a[1] == 1;
    static const u8 pr[] = {7, 8, 9, 14, 15, 16, 19, 20, 23, 24, 25, 26, 27, 36, 37, 38, 52, 53, 54, 55, 56, 57, 58, 59, 60, 128, 129, 130, 131, 132, 133, 134, 135, 168, 171, 174, 175, 185, 186, 187, 188, 189, 190, 191, 192, 193, 194, 195, 198, 199, 200, 201, 202, 203, 204, 205, 206, 207, 208, 209}; static const u8 vr[] = {9, 22, 28, 29, 34, 35, 36, 37, 38, 48, 136, 137, 139, 140, 141, 142, 143, 145, 146, 147, 148, 151, 152, 154, 155, 156, 157, 158, 159, 160, 161, 162, 163, 165, 166, 167, 170, 172, 173, 175, 178, 179, 180, 181, 182, 183, 184};
    if (all) for (int k = 7; k < 210; k++) ad(S_RS, k); else { if (px) for (u8 k : pr) ad(S_RS, k); if (vx) for (u8 k : vr) ad(S_RS, k); }
    for (int s = 0; s < 8; s++) for (int k = 1; k < 33; k++) if (px || k == 11 || k == 24) ad(S_TSS, s << 8 | k); if (px) { for (int s = 0; s < 16; s++) for (int k = 1; k < 14; k++) ad(S_SAMP, s << 8 | k); ad(S_PS, 0); for (int k = 0; k < 32; k++) ad(S_PC, k); for (int k = 0; k < 16; k++) ad(S_PI, k), ad(S_PB, k); }
    if (vx) { ad(S_VS, 0); ad(S_DECL, 0); for (int k = 0; k < 256; k++) ad(S_VC, k); for (int k = 0; k < 16; k++) ad(S_VI, k), ad(S_VB, k); for (auto &l : lamps) ad(S_LIGHT, l.first), ad(S_LIGHTON, l.first); }
    if (all) { for (int k = 0; k < 16; k++) ad(S_TEX, k), ad(S_STREAM, k); ad(S_INDEX, 0); ad(S_X, 2); ad(S_X, 3); for (int k = 16; k < 24; k++) ad(S_X, k); for (int k = 256; k < 260; k++) ad(S_X, k); ad(S_MAT, 0); for (int k = 0; k < 6; k++) ad(S_PLANE, k); ad(S_VIEW, 0); ad(S_SCISSOR, 0); }
    w32(a[2], publish(b, KBLOCK)); return OK;
}
METHOD(d_BeginBlock) { if (recording) return INVALIDCALL; recording = new Block; return OK; }
METHOD(d_EndBlock) { if (!recording) return INVALIDCALL; Block *b = recording; recording = nullptr; w32(a[1], publish(b, KBLOCK)); return OK; }
static int stage(u32 s) { return s < 16 ? s : s >= 256 && s < 261 ? 16 + s - 256 : -1; }
METHOD(d_GetTexture) { int s = stage(a[1]); if (s < 0) return INVALIDCALL; w32(a[2], st.tex[s]); if (st.tex[s]) addref(st.tex[s]); return OK; }
METHOD(d_SetTexture) { int s = stage(a[1]); if (s < 0) return INVALIDCALL; set1(S_TEX, s, a[2]); return OK; }
METHOD(d_GetTSS) { if (a[1] < 8 && a[2] < 33) w32(a[3], st.tss[a[1]][a[2]]); return OK; }
METHOD(d_SetTSS) { if (a[1] < 8 && a[2] < 33) set1(S_TSS, a[1] << 8 | a[2], a[3]); return OK; }
METHOD(d_GetSamp) { int s = stage(a[1]); if (s >= 0 && a[2] < 14) w32(a[3], st.samp[s][a[2]]); return OK; }
METHOD(d_SetSamp) { int s = stage(a[1]); if (s < 0 || a[2] >= 14) return INVALIDCALL; if (a[2] == 8 && a[3] && !logged("bias")) logf_("[d3d] mipmap bias %f", F(a[3])); if (a[2] == 11 && a[3] && !logged("srgb")) logf_("[d3d] sRGB texture"); set1(S_SAMP, s << 8 | a[2], a[3]); return OK; }
METHOD(d_Validate) { w32(a[1], 1); return OK; }
METHOD(d_SetScissor) { set_state(S_SCISSOR, 0, P(a[1])); return OK; }
METHOD(d_GetScissor) { memcpy(P(a[1]), st.scissor, 16); return OK; }
METHOD(d_DrawPrim) { Draw d = {}; d.prim = a[1]; d.start = a[2]; d.count = a[3]; return draw(d); }
METHOD(d_DrawIndexed) { Draw d = {}; d.prim = a[1]; d.base = (i32)a[2]; d.count = a[6]; Buffer *b = as<Buffer>(st.index); if (!b) return INVALIDCALL; d.indexed = true; d.wide = b->format == 102; u32 sz = d.wide ? 4 : 2; d.ioff = a[5] * sz; if (d.ioff + (u64)vertices(d.prim, d.count) * sz > b->size) return INVALIDCALL; if (d.prim == 6) d.icpu = M + b->mem + d.ioff; else { d.ib = buffer(b); } u32 r = draw(d); b->used = serial; return r; }
METHOD(d_DrawUP) { Draw d = {}; d.prim = a[1]; d.count = a[2]; d.stride = a[4]; u32 n = vertices(d.prim, d.count) * d.stride; if (!n) return OK; id<MTLBuffer> b; NSUInteger o; memcpy(ring_get(n, &b, &o), P(a[3]), n); d.vb = b; d.voff = o; u32 r = draw(d); Stream z = {0, 0, 0, 1}; set_state(S_STREAM, 0, &z); return r; }
METHOD(d_DrawIndexedUP) { Draw d = {}; d.prim = a[1]; d.count = a[4]; d.stride = a[8]; d.indexed = true; d.wide = a[6] == 102; u32 n = (a[2] + a[3]) * d.stride, m = vertices(d.prim, d.count) * (d.wide ? 4 : 2); if (!n || !m) return OK; id<MTLBuffer> b; NSUInteger o; memcpy(ring_get(n, &b, &o), P(a[7]), n); d.vb = b; d.voff = o; memcpy(ring_get(m, &b, &o), P(a[5]), m); d.ib = b; d.ioff = o; d.icpu = M + a[5]; u32 r = draw(d); Stream z = {0, 0, 0, 1}; set_state(S_STREAM, 0, &z); set1(S_INDEX, 0, 0); return r; }
METHOD(d_Process) { return last_error_once("ProcessVertices"); }
METHOD(d_CreateDecl) { Decl *d = new Decl; for (u32 p = a[1]; r16(p) != 0xff && d->e.size() < 64; p += 8) { Elem e; memcpy(&e, P(p), 8); d->e.push_back(e); if (e.usage == 9) d->rhw = true; } w32(a[2], publish(d, KDECL)); return OK; }
METHOD(d_SetDecl) { set1(S_DECL, 0, a[1]); return OK; }
METHOD(d_GetDecl) { w32(a[1], st.decl); if (st.decl) addref(st.decl); return OK; }
static u32 fvf_decl(u32 v) {
    static std::map<u32, u32> m; auto i = m.find(v); if (i != m.end()) return i->second; Decl *d = new Decl; d->fvf = v; u16 o = 0; auto ad = [&](u8 t, u8 u, u8 x) { static const u8 z[] = {4, 8, 12, 16, 4, 4}; d->e.push_back({0, o, t, 0, u, x}); o += z[t]; };
    u32 p = v & 0x400e; if (p == 4) { ad(3, 9, 0); d->rhw = true; } else if (p == 0x4002) ad(3, 0, 0); else { ad(2, 0, 0); if (p >= 6) { int n = (p - 4) / 2; bool ix = v & 0x9000; if (ix) n--; if (n) ad(n - 1, 1, 0); if (ix) ad(v & 0x1000 ? 5 : 4, 2, 0); } }
    if (v & 0x10) ad(2, 3, 0); if (v & 0x20) ad(0, 4, 0); if (v & 0x40) ad(4, 10, 0); if (v & 0x80) ad(4, 10, 1); for (u32 k = 0; k < (v >> 8 & 15); k++) { static const u8 t[] = {1, 2, 3, 0}; ad(t[v >> (16 + 2 * k) & 3], 5, k); } hold(d); return m[v] = publish(d, KDECL);
}
METHOD(d_SetFVF) { if (a[1]) set1(S_DECL, 0, fvf_decl(a[1])); return OK; }
METHOD(d_GetFVF) { w32(a[1], st.decl ? as<Decl>(st.decl)->fvf : 0); return OK; }
static u32 new_shader(u32 code, u32 out, Kind k) { Shader *s = new Shader; s->si = shader_scan((u32 *)P(code)); if (!s->si.ok || s->si.pixel != (k == KPS)) { logf_("[d3d] a shader of version %x", r32(code)); delete s; return INVALIDCALL; } s->code.assign((u32 *)P(code), (u32 *)P(code) + s->si.words); w32(out, publish(s, k)); return OK; }
METHOD(d_CreateVS) { return new_shader(a[1], a[2], KVS); }
METHOD(d_CreatePS) { return new_shader(a[1], a[2], KPS); }
METHOD(d_SetVS) { set1(S_VS, 0, a[1]); return OK; }
METHOD(d_SetPS) { set1(S_PS, 0, a[1]); return OK; }
METHOD(d_GetVS) { w32(a[1], st.vs); if (st.vs) addref(st.vs); return OK; }
METHOD(d_GetPS) { w32(a[1], st.ps); if (st.ps) addref(st.ps); return OK; }
#define CONSTS(N, K, ARR, MAX, Z) METHOD(d_Set##N) { if (a[1] + a[3] > MAX) return INVALIDCALL; if (!recording) { memcpy(&ARR[a[1]], P(a[2]), a[3] * Z); return OK; } for (u32 j = 0; j < a[3]; j++) set_state(K, a[1] + j, P(a[2] + Z * j)); return OK; } METHOD(d_Get##N) { if (a[1] + a[3] > MAX) return INVALIDCALL; memcpy(P(a[2]), &ARR[a[1]], a[3] * Z); return OK; }
CONSTS(VCF, S_VC, st.vc, 256, 16) CONSTS(VCI, S_VI, st.vi, 16, 16) CONSTS(VCB, S_VB, st.vb, 16, 4) CONSTS(PCF, S_PC, st.pc, 224, 16) CONSTS(PCI, S_PI, st.pi, 16, 16) CONSTS(PCB, S_PB, st.pb, 16, 4)
METHOD(d_SetStream) { if (a[1] >= 16) return INVALIDCALL; Stream s = {a[2], a[3], a[4], st.stream[a[1]].freq}; set_state(S_STREAM, a[1], &s); return OK; }
METHOD(d_GetStream) { Stream &s = st.stream[a[1] & 15]; w32(a[2], s.buf); w32(a[3], s.off); w32(a[4], s.stride); if (s.buf) addref(s.buf); return OK; }
METHOD(d_SetFreq) { if (a[2] != 1 && !logged("instancing")) logf_("[d3d] stream frequency %x", a[2]); return OK; }
METHOD(d_GetFreq) { w32(a[2], 1); return OK; }
METHOD(d_SetIndices) { set1(S_INDEX, 0, a[1]); return OK; }
METHOD(d_GetIndices) { w32(a[1], st.index); if (st.index) addref(st.index); return OK; }
METHOD(d_CreateQuery) { if (a[1] != 8 && a[1] != 9) return NOTAVAILABLE; if (!a[2]) return OK; Query *q = new Query; q->type = a[1]; w32(a[2], publish(q, KQUERY)); return OK; }
METHOD(d_GetSwapChain) { if (a[1]) return INVALIDCALL; static u32 g; if (!g) g = publish(new Object, KSWAP); w32(a[2], g); addref(g); return OK; }
METHOD(d_one) { return 1; }
METHOD(w_Present) { return d_Present(c, a); }
METHOD(w_GetFront) { u32 v[3] = {a[0], 0, a[1]}; return d_GetFront(c, v); }
METHOD(w_GetBack) { w32(a[3], back); addref(back); return OK; }
METHOD(w_GetMode) { u32 v[3] = {a[0], 0, a[1]}; return d_GetDisplayMode(c, v); }
METHOD(w_GetPP) { memcpy(P(a[1]), pp, 56); return OK; }
METHOD(d_NewSwap) { return last_error_once("a second swap chain"); }
METHOD(d_GetRaster) { w32(a[2], 0); w32(a[2] + 4, 0); return OK; }

// ---------------------------------------------------------------- IDirect3D9
static vector<std::pair<int, int>> &modes() { static vector<std::pair<int, int>> m; if (m.empty()) { int w, h; mac_screen(&w, &h); m = {{1024, 768}, {1152, 864}, {1280, 720}, {1280, 800}, {1280, 960}, {1280, 1024}, {1440, 900}, {1600, 900}, {1600, 1200}, {1680, 1050}, {1920, 1080}, {1920, 1200}, {2560, 1440}, {2560, 1600}, {3840, 2160}}; m.push_back({w, h}); if (size_w) m.push_back({size_w, size_h}); double k = ((__bridge CAMetalLayer *)mac_layer()).contentsScale; m.push_back({(int)(w * k), (int)(h * k)}); std::sort(m.begin(), m.end()); m.erase(std::unique(m.begin(), m.end()), m.end()); m.erase(std::remove_if(m.begin(), m.end(), [&](auto &p) { return p.first > w * k || p.second > h * k; }), m.end()); } return m; }
METHOD(g_Adapters) { return 1; }
METHOD(g_Ident) { u32 p = a[3]; memset(P(p), 0, 1100); strcpy(S(p), "ati2dvag.dll"); strcpy(S(p + 512), "RADEON X800 Series"); strcpy(S(p + 1024), "\\\\.\\DISPLAY1"); w64(p + 1056, 0x0006000e000a1a05ull); w32(p + 1064, 0x1002); w32(p + 1068, 0x4a49); w32(p + 1072, 0x00021002); w32(p + 1080, 0x12345678); w32(p + 1096, 1); return OK; }
static bool screen_fmt(u32 f) { return f == 22; }
METHOD(g_ModeCount) { return screen_fmt(a[2]) ? (u32)modes().size() : 0; }
METHOD(g_EnumModes) { if (!screen_fmt(a[2]) || a[3] >= modes().size()) return INVALIDCALL; mode_out(a[4], modes()[a[3]].first, modes()[a[3]].second); return OK; }
METHOD(g_Mode) { int w, h; mac_screen(&w, &h); mode_out(a[2], w, h); return OK; }
METHOD(g_CheckType) { return screen_fmt(a[3]) && (a[4] == 21 || a[4] == 22 || (a[4] == 0 && a[5])) ? OK : NOTAVAILABLE; }
METHOD(g_CheckFormat) {                                      // adapter, device, screen, usage, type, format
    u32 us = a[4], f = a[6]; if (!fmt_(f)) return NOTAVAILABLE; if (us & 2) return depth_fmt(f) && a[5] == 1 ? OK : NOTAVAILABLE; if (depth_fmt(f)) return NOTAVAILABLE;
    if (us & 1 && !(f == 21 || f == 22 || f == 32 || f == 23 || f == 25 || (f >= 111 && f <= 116) || f == 34 || f == 36)) return NOTAVAILABLE; if (us & 0x400 && fmt_(f)->block > 1) return 0x0876086f; return OK;
}
METHOD(g_CheckMS) { if (a[6]) w32(a[6], a[5] == 1 ? 4 : 1); if (a[5] == 0) return OK; u32 n = a[5]; if (n == 1) return OK; return (n == 2 || n == 4 || n == 8) && [MTLCreateSystemDefaultDevice() supportsTextureSampleCount:n] ? OK : NOTAVAILABLE; }
METHOD(g_CheckDS) { return depth_fmt(a[5]) ? OK : NOTAVAILABLE; }
METHOD(g_Caps) { caps(a[3]); return OK; }
METHOD(g_Monitor) { return 0x10001; }
METHOD(g_CreateDevice) {
    if (have_dev) { logf_("[d3d] a second device"); return INVALIDCALL; } memcpy(pp, P(a[5]), 56); have_dev = true;
    if (!dev) { dev = MTLCreateSystemDefaultDevice(); queue = [dev newCommandQueue]; frames = dispatch_semaphore_create(3); CAMetalLayer *l = (__bridge CAMetalLayer *)mac_layer(); l.device = dev; l.pixelFormat = MTLPixelFormatBGRA8Unorm; l.framebufferOnly = YES; l.maximumDrawableCount = 3; }
    memset(&st, 0, sizeof st); defaults(); dev_guest = publish(new Object, KDEVICE); make_back(); memcpy(P(a[5]), pp, 56); w32(a[6], dev_guest); return OK;
}

struct Mth { const char *n; int args; HostFn f; };
static void table(Kind k, std::initializer_list<Mth> l) { u32 t = galloc(4 * (u32)l.size()), i = 0; for (auto &m : l) w32(t + 4 * i++, thunk(m.n, m.args, m.f)); vtables[k] = t; }
#define UNK(R) {"QueryInterface", 3, o_QI}, {"AddRef", 1, o_AddRef}, {"Release", 1, R}
#define RES(R) UNK(R), {"GetDevice", 2, o_GetDevice}, {"SetPrivateData", 5, o_SetPriv}, {"GetPrivateData", 4, o_GetPriv}, {"FreePrivateData", 2, o_FreePriv}, {"SetPriority", 2, o_zero}, {"GetPriority", 1, o_zero}, {"PreLoad", 1, o_zero}, {"GetType", 1, t_GetType}
#define TEXS {"SetLOD", 2, o_zero}, {"GetLOD", 1, o_zero}, {"GetLevelCount", 1, t_GetLevelCount}, {"SetAutoGenFilterType", 2, o_zero}, {"GetAutoGenFilterType", 1, d_one}, {"GenerateMipSubLevels", 1, o_zero}
static void tables() {
    table(KD3D, {UNK(o_Release), {"RegisterSoftwareDevice", 2, o_bad}, {"GetAdapterCount", 1, g_Adapters}, {"GetAdapterIdentifier", 4, g_Ident}, {"GetAdapterModeCount", 3, g_ModeCount}, {"EnumAdapterModes", 5, g_EnumModes}, {"GetAdapterDisplayMode", 3, g_Mode}, {"CheckDeviceType", 6, g_CheckType}, {"CheckDeviceFormat", 7, g_CheckFormat}, {"CheckDeviceMultiSampleType", 7, g_CheckMS}, {"CheckDepthStencilMatch", 6, g_CheckDS}, {"CheckDeviceFormatConversion", 5, o_zero}, {"GetDeviceCaps", 4, g_Caps}, {"GetAdapterMonitor", 2, g_Monitor}, {"CreateDevice", 7, g_CreateDevice}});
    table(KDEVICE, {UNK(o_Release), {"TestCooperativeLevel", 1, d_TestCoop}, {"GetAvailableTextureMem", 1, d_TexMem}, {"EvictManagedResources", 1, o_zero}, {"GetDirect3D", 2, d_GetD3D}, {"GetDeviceCaps", 2, d_GetCaps}, {"GetDisplayMode", 3, d_GetDisplayMode}, {"GetCreationParameters", 2, d_GetCreation}, {"SetCursorProperties", 4, d_SetCursorProps}, {"SetCursorPosition", 4, d_SetCursorPos}, {"ShowCursor", 2, d_ShowCursor}, {"CreateAdditionalSwapChain", 3, d_NewSwap}, {"GetSwapChain", 3, d_GetSwapChain}, {"GetNumberOfSwapChains", 1, d_one}, {"Reset", 2, d_Reset}, {"Present", 5, d_Present}, {"GetBackBuffer", 5, d_GetBackBuffer}, {"GetRasterStatus", 3, d_GetRaster}, {"SetDialogBoxMode", 2, o_zero}, {"SetGammaRamp", 4, o_zero}, {"GetGammaRamp", 3, o_zero},
        {"CreateTexture", 9, d_CreateTexture}, {"CreateVolumeTexture", 10, d_CreateVolume}, {"CreateCubeTexture", 8, d_CreateCube}, {"CreateVertexBuffer", 7, d_CreateVB}, {"CreateIndexBuffer", 7, d_CreateIB}, {"CreateRenderTarget", 9, d_CreateRT}, {"CreateDepthStencilSurface", 9, d_CreateDS}, {"UpdateSurface", 5, d_UpdateSurface}, {"UpdateTexture", 3, d_UpdateTexture}, {"GetRenderTargetData", 3, d_GetRTData}, {"GetFrontBufferData", 3, d_GetFront}, {"StretchRect", 6, d_StretchRect}, {"ColorFill", 4, d_ColorFill}, {"CreateOffscreenPlainSurface", 7, d_CreateOffscreen}, {"SetRenderTarget", 3, d_SetRT}, {"GetRenderTarget", 3, d_GetRT}, {"SetDepthStencilSurface", 2, d_SetDS}, {"GetDepthStencilSurface", 2, d_GetDS}, {"BeginScene", 1, d_Scene}, {"EndScene", 1, d_Scene}, {"Clear", 7, d_Clear},
        {"SetTransform", 3, d_SetTransform}, {"GetTransform", 3, d_GetTransform}, {"MultiplyTransform", 3, d_MulTransform}, {"SetViewport", 2, d_SetViewport}, {"GetViewport", 2, d_GetViewport}, {"SetMaterial", 2, d_SetMaterial}, {"GetMaterial", 2, d_GetMaterial}, {"SetLight", 3, d_SetLight}, {"GetLight", 3, d_GetLight}, {"LightEnable", 3, d_LightEnable}, {"GetLightEnable", 3, d_GetLightEnable}, {"SetClipPlane", 3, d_SetClipPlane}, {"GetClipPlane", 3, d_GetClipPlane}, {"SetRenderState", 3, d_SetRS}, {"GetRenderState", 3, d_GetRS}, {"CreateStateBlock", 3, d_CreateBlock}, {"BeginStateBlock", 1, d_BeginBlock}, {"EndStateBlock", 2, d_EndBlock}, {"SetClipStatus", 2, o_zero}, {"GetClipStatus", 2, o_zero}, {"GetTexture", 3, d_GetTexture}, {"SetTexture", 3, d_SetTexture}, {"GetTextureStageState", 4, d_GetTSS}, {"SetTextureStageState", 4, d_SetTSS}, {"GetSamplerState", 4, d_GetSamp}, {"SetSamplerState", 4, d_SetSamp}, {"ValidateDevice", 2, d_Validate}, {"SetPaletteEntries", 3, o_zero}, {"GetPaletteEntries", 3, o_zero}, {"SetCurrentTexturePalette", 2, o_zero}, {"GetCurrentTexturePalette", 2, o_zero}, {"SetScissorRect", 2, d_SetScissor}, {"GetScissorRect", 2, d_GetScissor}, {"SetSoftwareVertexProcessing", 2, o_zero}, {"GetSoftwareVertexProcessing", 1, o_zero}, {"SetNPatchMode", 2, o_zero}, {"GetNPatchMode", 1, o_zero},
        {"DrawPrimitive", 4, d_DrawPrim}, {"DrawIndexedPrimitive", 7, d_DrawIndexed}, {"DrawPrimitiveUP", 5, d_DrawUP}, {"DrawIndexedPrimitiveUP", 9, d_DrawIndexedUP}, {"ProcessVertices", 7, d_Process}, {"CreateVertexDeclaration", 3, d_CreateDecl}, {"SetVertexDeclaration", 2, d_SetDecl}, {"GetVertexDeclaration", 2, d_GetDecl}, {"SetFVF", 2, d_SetFVF}, {"GetFVF", 2, d_GetFVF}, {"CreateVertexShader", 3, d_CreateVS}, {"SetVertexShader", 2, d_SetVS}, {"GetVertexShader", 2, d_GetVS}, {"SetVertexShaderConstantF", 4, d_SetVCF}, {"GetVertexShaderConstantF", 4, d_GetVCF}, {"SetVertexShaderConstantI", 4, d_SetVCI}, {"GetVertexShaderConstantI", 4, d_GetVCI}, {"SetVertexShaderConstantB", 4, d_SetVCB}, {"GetVertexShaderConstantB", 4, d_GetVCB}, {"SetStreamSource", 5, d_SetStream}, {"GetStreamSource", 5, d_GetStream}, {"SetStreamSourceFreq", 3, d_SetFreq}, {"GetStreamSourceFreq", 3, d_GetFreq}, {"SetIndices", 2, d_SetIndices}, {"GetIndices", 2, d_GetIndices}, {"CreatePixelShader", 3, d_CreatePS}, {"SetPixelShader", 2, d_SetPS}, {"GetPixelShader", 2, d_GetPS}, {"SetPixelShaderConstantF", 4, d_SetPCF}, {"GetPixelShaderConstantF", 4, d_GetPCF}, {"SetPixelShaderConstantI", 4, d_SetPCI}, {"GetPixelShaderConstantI", 4, d_GetPCI}, {"SetPixelShaderConstantB", 4, d_SetPCB}, {"GetPixelShaderConstantB", 4, d_GetPCB}, {"DrawRectPatch", 4, o_bad}, {"DrawTriPatch", 4, o_bad}, {"DeletePatch", 2, o_bad}, {"CreateQuery", 3, d_CreateQuery}});
    table(KTEXTURE, {RES(o_Release), TEXS, {"GetLevelDesc", 3, t_GetLevelDesc}, {"GetSurfaceLevel", 3, t_GetSurfaceLevel}, {"LockRect", 5, t_LockRect}, {"UnlockRect", 2, t_UnlockRect}, {"AddDirtyRect", 2, o_zero}});
    table(KVOLUME, {RES(o_Release), TEXS, {"GetLevelDesc", 3, t_GetLevelDesc}, {"GetVolumeLevel", 3, t_GetVolumeLevel}, {"LockBox", 5, t_LockBox}, {"UnlockBox", 2, t_UnlockRect}, {"AddDirtyBox", 2, o_zero}});
    table(KCUBE, {RES(o_Release), TEXS, {"GetLevelDesc", 3, t_GetLevelDesc}, {"GetCubeMapSurface", 4, t_GetCubeSurface}, {"LockRect", 6, t_CubeLock}, {"UnlockRect", 3, t_CubeUnlock}, {"AddDirtyRect", 3, o_zero}});
    table(KSURFACE, {RES(s_Release), {"GetContainer", 3, s_GetContainer}, {"GetDesc", 2, s_GetDesc}, {"LockRect", 4, s_LockRect}, {"UnlockRect", 1, s_UnlockRect}, {"GetDC", 2, s_GetDC}, {"ReleaseDC", 2, o_bad}});
    table(KVOLLEVEL, {UNK(s_Release), {"GetDevice", 2, o_GetDevice}, {"SetPrivateData", 5, o_SetPriv}, {"GetPrivateData", 4, o_GetPriv}, {"FreePrivateData", 2, o_FreePriv}, {"GetContainer", 3, s_GetContainer}, {"GetDesc", 2, s_GetDesc}, {"LockBox", 4, s_LockBox}, {"UnlockBox", 1, s_UnlockRect}});
    table(KVB, {RES(o_Release), {"Lock", 5, b_Lock}, {"Unlock", 1, b_Unlock}, {"GetDesc", 2, b_GetDesc}}); vtables[KIB] = vtables[KVB];
    table(KDECL, {UNK(o_Release), {"GetDevice", 2, o_GetDevice}, {"GetDeclaration", 3, v_GetDeclaration}}); table(KVS, {UNK(o_Release), {"GetDevice", 2, o_GetDevice}, {"GetFunction", 3, h_GetFunction}}); vtables[KPS] = vtables[KVS];
    table(KBLOCK, {UNK(k_Release), {"GetDevice", 2, o_GetDevice}, {"Capture", 1, k_Capture}, {"Apply", 1, k_Apply}}); table(KQUERY, {UNK(o_Release), {"GetDevice", 2, o_GetDevice}, {"GetType", 1, q_GetType}, {"GetDataSize", 1, q_GetDataSize}, {"Issue", 2, o_zero}, {"GetData", 4, q_GetData}});
    table(KSWAP, {UNK(o_Release), {"Present", 6, w_Present}, {"GetFrontBufferData", 2, w_GetFront}, {"GetBackBuffer", 4, w_GetBack}, {"GetRasterStatus", 2, o_zero}, {"GetDisplayMode", 2, w_GetMode}, {"GetDevice", 2, o_GetDevice}, {"GetPresentParameters", 2, w_GetPP}});
}
API(d3d9, Direct3DCreate9, 1) { if (!vtables[0]) tables(); Object *o = new Object; return d3d_guest = publish(o, KD3D); }
API(d3d9, DebugSetMute, 1) { return 0; }
API(d3d9, D3DPERF_BeginEvent, 2) { return 0; }
API(d3d9, D3DPERF_EndEvent, 0) { return 0; }
API(d3d9, D3DPERF_SetMarker, 2) { return 0; }
API(d3d9, D3DPERF_SetRegion, 2) { return 0; }
API(d3d9, D3DPERF_QueryRepeatFrame, 0) { return 0; }
API(d3d9, D3DPERF_SetOptions, 1) { return 0; }
API(d3d9, D3DPERF_GetStatus, 0) { return 0; }
// A graphics add-on exports these whether or not they are here, and passes calls on. D3DX asks for the validator when it
// compiles a shader, and does without one if it gets none.
API(d3d9, Direct3DShaderValidatorCreate9, 0) { return 0; }
API(d3d9, Direct3DCreate9Ex, 2) { if (a[1]) w32(a[1], 0); return 0x8876086a; }   // D3DERR_NOTAVAILABLE
