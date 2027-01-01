// SPDX-License-Identifier: GPL-3.0-or-later
#include <CommonCrypto/CommonDigest.h>
#include "win.h"
#include <ctype.h>
#include <pthread.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

u8 *M;
static i32 *T;                                            // guest address -> host code, relative to rt_base
extern char rt_base[], rt_thunk[], rt_enter_ret[];
i32 code_at(u32 a) { return T[a]; }
void *code_set(u32 a, void *h) { void *o = rt_base + T[a]; T[a] = (i32)((char *)h - rt_base); return o; }
u32 rt_enter(Ctx *, u32 addr);
__thread Ctx *cur;
int trace, fptrap;
char game_dir[1024], data_dir[1024];

const char *env(const char *n) { const char *v = getenv(n); return v && *v ? v : NULL; }
void logf_(const char *fmt, ...) {
    static u32 lines; if (++lines > 20000 && strncmp(fmt, "[fatal]", 7) && !env("CIV_DRIVE")) return;     // a log, not a disk full
    char b[2048];
    va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
    fputs(b, stderr); fputc('\n', stderr);
}
void fatal(const char *fmt, ...) {
    char b[2048];
    va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
    fprintf(stderr, "[fatal] %s\n", b);
    if (cur) backtrace_guest(cur);
    fflush(stderr);
    abort();
}

// ---------------------------------------------------------------- memory
#define HEAP_LO 0x20000000u
#define HEAP_HI 0x7b000000u
#define HIGH_LO 0x80000000u
#define HIGH_HI 0xf0000000u
#define THUNKS 0xfe000000u
#define UNIT 0x10000u
#define MAGIC 0xfffffff0u

static u32 units[0x10000];                                // at the first unit of an area: its length in units
static u32 vm_hint = HEAP_LO >> 16;
static pthread_mutex_t mem_lock = PTHREAD_MUTEX_INITIALIZER;

void mem_init(void) {
    u64 G4 = 1ull << 32;
    u8 *p = mmap(NULL, 6 * G4, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) fatal("no address space");
    M = (u8 *)(((u64)p + G4 - 1) & ~(G4 - 1));
    if (mprotect(M + UNIT, G4 - UNIT, PROT_READ | PROT_WRITE)) fatal("guest memory");
    T = mmap(NULL, 4 * G4, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    if (T == MAP_FAILED) fatal("no address space");
}
static u32 vm_find(u32 lo, u32 hi, u32 n) {
    for (u32 k = lo; k + n <= hi;) {
        u32 run = 0;
        while (run < n && !units[k + run]) run++;
        if (run == n) return k;
        k += run;
        k += units[k] == ~0u ? 1 : units[k];
    }
    return 0;
}
u32 vm_alloc(u32 at, u32 size) {
    u32 n = (u32)(((u64)size + UNIT - 1) >> 16);
    if (!n) n = 1;
    pthread_mutex_lock(&mem_lock);
    u32 k = 0;
    if (at) { k = at >> 16; for (u32 j = 0; j < n; j++) if (units[k + j]) { k = 0; break; } }
    else {
        k = vm_find(vm_hint, HEAP_HI >> 16, n);
        if (!k) k = vm_find(HEAP_LO >> 16, HEAP_HI >> 16, n);
        if (!k) k = vm_find(HIGH_LO >> 16, HIGH_HI >> 16, n);
        else vm_hint = k + n < HEAP_HI >> 16 ? k + n : HEAP_LO >> 16;
    }
    if (k) { units[k] = n; for (u32 j = 1; j < n; j++) units[k + j] = ~0u; }
    pthread_mutex_unlock(&mem_lock);
    return k << 16;
}
void vm_free(u32 a) {
    pthread_mutex_lock(&mem_lock);
    u32 k = a >> 16, n = units[k];
    if (n && n != ~0u && !(a & 0xffff)) {
        // fresh pages: the next owner gets zeros, and the memory goes back
        if (mmap(M + a, (size_t)n << 16, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == MAP_FAILED) memset(M + a, 0, (size_t)n << 16);
        for (u32 j = 0; j < n; j++) units[k + j] = 0;
        if (k < vm_hint && k >= HEAP_LO >> 16) vm_hint = k;
    }
    pthread_mutex_unlock(&mem_lock);
}

// The heap: size classes in 1 MB slabs; bigger blocks get their own units. A header of 16 bytes holds the size.
enum { CLASSES = 40 };
static u32 csize[CLASSES], cfree[CLASSES], slab, slab_end;
static pthread_mutex_t heap_lock = PTHREAD_MUTEX_INITIALIZER;
static int cls(u32 n) { for (int k = 0; k < CLASSES; k++) if (n <= csize[k]) return k; return -1; }
static u8 clsmap[2049];
static void heap_init(void) {
    u32 s = 16;
    for (int k = 0; k < CLASSES; k++) { csize[k] = s; s += s < 256 ? 16 : s < 1024 ? 64 : s / 4 & ~15u; }
    for (int k = 0; k <= 2048; k++) clsmap[k] = cls(k);
}
#define USED 0xa110c8edu
#define FREED 0xf4eef4eeu
u32 galloc(u32 size) {
    if (!csize[0]) heap_init();
    int k = size <= 2048 ? clsmap[size] : cls(size);
    u32 a;
    if (k < 0) {
        if (size > 0xf0000000u) return 0;
        a = vm_alloc(0, size + 16);
        if (!a) { logf_("[memory] %u bytes: none left", size); return 0; }
    } else {
        pthread_mutex_lock(&heap_lock);
        a = cfree[k];
        if (a) cfree[k] = r32(a + 16);
        else {
            u32 n = csize[k] + 16;
            if (slab + n > slab_end) { slab = vm_alloc(0, 1 << 20); slab_end = slab + (1 << 20); if (!slab) { slab_end = 0; pthread_mutex_unlock(&heap_lock); return 0; } }
            a = slab; slab += n;
        }
        pthread_mutex_unlock(&heap_lock);
        memset(M + a + 16, 0, size);
    }
    w32(a, size); w32(a + 4, USED); w32(a + 8, k);
    return a + 16;
}
static bool valid(u32 a) { return a > UNIT && !(a & 15) && r32(a - 12) == USED; }
void gfree(u32 a) {
    if (!a) return;
    if (!valid(a)) { static int n; if (n++ < 20) logf_("[memory] free of %08x, which is no block", a); return; }
    i32 k = (i32)r32(a - 8);
    w32(a - 12, FREED);
    if (k < 0) { vm_free(a - 16); return; }
    pthread_mutex_lock(&heap_lock);
    w32(a, cfree[k]); cfree[k] = a - 16;
    pthread_mutex_unlock(&heap_lock);
}
u32 gsize(u32 a) { return valid(a) ? r32(a - 16) : 0xffffffffu; }
u32 grealloc(u32 a, u32 size) {
    if (!a) return galloc(size);
    u32 old = gsize(a);
    if (old == 0xffffffffu) return 0;
    i32 k = (i32)r32(a - 8);
    if (k >= 0 ? size <= csize[k] : size > old / 2 && size <= ((old + 16 + UNIT - 1) & ~(UNIT - 1)) - 16) {
        if (size > old) memset(M + a + old, 0, size - old);
        w32(a - 16, size);
        return a;
    }
    u32 b = galloc(size);
    if (!b) return 0;
    memcpy(M + b, M + a, old < size ? old : size);
    gfree(a);
    return b;
}
u32 gstr(const char *s) { u32 n = (u32)strlen(s) + 1, a = galloc(n); memcpy(M + a, s, n); return a; }

// ---------------------------------------------------------------- functions the guest calls
#define MAXTHUNKS 8192
static Api *thunks[MAXTHUNKS];
static int nthunks;
static Api *apis[1024];
static u32 hash(const char *s) { u32 h = 5381; for (; *s; s++) h = h * 33 ^ (u8)*s; return h % 1024; }
void api_add(Api *x) { u32 h = hash(x->name); x->next = apis[h]; apis[h] = x; }
static void place(Api *x) {
    if (nthunks == MAXTHUNKS) fatal("too many host functions");
    thunks[nthunks] = x;
    x->addr = THUNKS + 16 * nthunks++;
    T[x->addr] = (i32)(rt_thunk - rt_base);
}
u32 api_addr(const char *dll, const char *name) {
    char n[200];                                          // _Name@8 -> Name
    const char *s = name;
    if (*s == '_' && strchr(s, '@')) { snprintf(n, sizeof n, "%s", s + 1); *strchr(n, '@') = 0; s = n; }
    if (dll && !strncmp(dll, "wsock32", 7)) dll = "ws2_32"; // the same functions under the same numbers
    size_t d = dll ? strcspn(dll, ".") : 0;
    for (Api *x = apis[hash(s)]; x; x = x->next)
        if (!strcmp(x->name, s) && (!dll || (!strncasecmp(x->dll, dll, d) && !x->dll[d]))) { if (!x->addr) place(x); return x->addr; }
    return 0;
}
u32 thunk(const char *name, int n, HostFn fn) {
    Api *x = calloc(1, sizeof *x);
    *x = (Api){"", name, n, fn};
    place(x);
    return x->addr;
}
const char *thunk_name(u32 a) { a = (a - THUNKS) / 16; return a < (u32)nthunks ? thunks[a]->name : "?"; }

typedef struct Hook { u32 addr; Api x; struct Hook *next; } Hook;
static Hook *hooks[256];
void hook(u32 addr, const char *name, int n, HostFn fn) {
    Hook *h = calloc(1, sizeof *h);
    h->addr = addr; h->x = (Api){"", name, n, fn, addr};
    h->next = hooks[addr >> 4 & 255]; hooks[addr >> 4 & 255] = h;
}

static void yield_lock(void);
extern volatile int lock_waiters;
static __thread u32 calls;
void interpret(Ctx *c, u32 addr);
static bool vm_used(u32 a) { return units[a >> 16]; }
void rt_host(Ctx *c, u32 addr) {
    Api *x = NULL;
    u32 k = (addr - THUNKS) / 16;
    if (addr >= THUNKS && k < (u32)nthunks) x = thunks[k];
    else for (Hook *h = hooks[addr >> 4 & 255]; h; h = h->next) if (h->addr == addr) { x = &h->x; break; }
    if (!x) {
        u32 ra = r32(c->r[4]);
        if (addr >= 0x20000000 && addr < 0xf0000000 && !module_at(addr) && vm_used(addr)) { interpret(c, addr); return; }
        u64 *f = c->seg; if (f) { logf_("[fatal] the last calls:"); for (int k = 0; k < 6; k++) logf_("  %s", host_where((void *)f[2 * k])); }
        fatal("no code at %s (called from %s)", where(addr), where(ra));
    }
    x->count++;
    if (lock_waiters && (++calls & 63) == 0) yield_lock();
    u32 *a = (u32 *)(M + c->r[4] + 4);
    static const char *only; static bool asked; if (!asked) { asked = true; only = env("CIV_ONLY"); }     // only names with this in them
    bool tr = trace && (!only || strstr(x->name, only) || (*only == '#' && *x->name == '#'));
    static int fpw = -1, fpd[4]; if (fpw < 0) fpw = env("CIV_FPCHECK") ? 1 : 0;
    if (fpw) { int d = (int)(c->fpstack + 2048 - c->fp); static int most; static char lastw[200]; if (d != most && fpd[0] < 60) { fpd[0]++; fprintf(stderr, "[x87] depth %d, top %g at %s from %s\n", d, c->fp[0], x->name, where(r32(c->r[4]))); most = d; fprintf(stderr, "   before: %s\n", lastw); if (d > 16 && !fpd[1]++) backtrace_guest(c); } snprintf(lastw, sizeof lastw, "%s from %s", x->name, where(r32(c->r[4]))); }
    if (tr) {
        fprintf(stderr, "[%u] %s(", c->tid, x->name);
        for (int j = 0; j < (x->n ? x->n : 4); j++) fprintf(stderr, j ? ", %x" : "%x", a[j]);
        if (strstr(x->name, "FileA") || strstr(x->name, "AttributesA") || strstr(x->name, "MessageBoxA") || strstr(x->name, "DebugStringA")) fprintf(stderr, " \"%s\"", a[0] > 0xffff ? S(a[0]) : "");
        fprintf(stderr, ") from %s\n", where(r32(c->r[4])));
    }
    u32 esp = c->r[4];
    c->last_api = x->addr;
    if (fptrap) { u64 f; __asm__ volatile("mrs %0, fpcr" : "=r"(f)); __asm__ volatile("msr fpcr, %0" :: "r"(f & ~0x700ull)); }
    c->r[0] = x->fn(c, a);
    if (fptrap) { u64 f; __asm__ volatile("mrs %0, fpcr" : "=r"(f)); __asm__ volatile("msr fpcr, %0" :: "r"(f | 0x100 * fptrap)); }
    c->r[4] = esp + 4 + 4 * x->n;
    if (tr && trace > 1) fprintf(stderr, "[%u]   = %x\n", c->tid, c->r[0]);
}

void rt_trap_c(Ctx *c, u32 addr) {
    u32 b = r32(addr);
    if ((b & 0xff) == 0xcc) { static int n; if (n++ < 10) logf_("[int3] at %s", where(addr)); return; }
    fatal("cannot run the instruction at %s: %02x %02x %02x %02x", where(addr), b & 255, b >> 8 & 255, b >> 16 & 255, b >> 24);
}

// ---------------------------------------------------------------- returns that do not match their call (rt_ret_far)
static u32 guest_ret(u64 lr) {                            // the guest address the call with this return address pushed
    if (lr == (u64)rt_enter_ret) return MAGIC;
    u32 lo, hi;
    memcpy(&lo, (void *)(lr - 16), 4); memcpy(&hi, (void *)(lr - 12), 4);
    if ((lo & 0xffe0001f) != 0x52800010 || (hi & 0xffe0001f) != 0x72a00010) return 0;
    return (lo >> 5 & 0xffff) | (hi >> 5 & 0xffff) << 16;
}
typedef struct { u64 sp, pc; } Resume;
Resume rt_ret_find(Ctx *c, u64 *top, u64 esp) {
    u32 v = r32((u32)esp);
    if (esp < top[1] && v == guest_ret(top[0])) return (Resume){(u64)(top + 2), top[0]};       // moved its frame: alloca, prologs
    if (esp > top[1] || !top[1]) {
        u64 *seg = c->seg;
        for (u64 *p = top;;) {
            if (!p[1]) {                                  // where this stretch began: on in the one that called C
                p = (u64 *)p[0];
                if (!p) break;
                seg = (u64 *)p[-2];                       // what rt_thunk saved there
                continue;
            }
            if (p[1] == esp) { c->seg = seg; return (Resume){(u64)(p + 2), p[0]}; }
            p += 2;
        }
    }
    i32 t = T[v];                                         // push address; ret
    if (!t) { u64 *p = top; for (int k = 0; k < 12 && p[1]; k++, p += 2) logf_("  called from %s, esp %08x", where(guest_ret(p[0])), (u32)p[1]); }
    if (!t) fatal("return to %s with esp %08x", where(v), (u32)esp);
    return (Resume){(u64)top, (u64)(rt_base + t + 4)};
}

// ---------------------------------------------------------------- calls into the guest
u32 guest_callv(u32 addr, int n, const u32 *args) {
    Ctx *c = cur;
    if (!c) fatal("a call into the game from a thread it does not know");
    u32 save[8];
    memcpy(save, c->r, sizeof save);
    u32 sp = (c->r[4] - 4 * n) & ~15u;
    for (int k = 0; k < n; k++) w32(sp + 4 * k, args[k]);
    sp -= 4; w32(sp, MAGIC);
    c->r[4] = sp;
    u32 r = rt_enter(c, addr);
    u32 edx = c->r[2];
    memcpy(c->r, save, sizeof save);
    c->r[2] = edx;
    return r;
}
u32 guest_call(u32 addr, int n, ...) {
    u32 v[16]; va_list a; va_start(a, n);
    for (int k = 0; k < n; k++) v[k] = va_arg(a, u32);
    va_end(a);
    return guest_callv(addr, n, v);
}
u32 guest_method(u32 obj, int slot, int n, ...) {
    u32 v[17] = {obj}; va_list a; va_start(a, n);
    for (int k = 0; k < n; k++) v[k + 1] = va_arg(a, u32);
    va_end(a);
    return guest_callv(r32(r32(obj) + 4 * slot), n + 1, v);
}

// ---------------------------------------------------------------- one guest thread at a time
static pthread_mutex_t gl = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gc = PTHREAD_COND_INITIALIZER;
static u64 next_ticket, serving;
volatile int lock_waiters;
void guest_lock(void) {
    pthread_mutex_lock(&gl);
    u64 t = next_ticket++;
    lock_waiters++;
    while (t != serving) pthread_cond_wait(&gc, &gl);
    lock_waiters--;
    pthread_mutex_unlock(&gl);
}
void guest_unlock(void) {
    pthread_mutex_lock(&gl);
    serving++;
    if (lock_waiters) pthread_cond_broadcast(&gc);
    pthread_mutex_unlock(&gl);
}
static void yield_lock(void) { guest_unlock(); guest_lock(); }

static u32 next_tid = 0x100;
static u32 peb;
Ctx *ctx_new(u32 stack) {
    Ctx *c = NULL;
    posix_memalign((void **)&c, 65536, sizeof *c);
    memset(c, 0, sizeof *c);
    if (stack < 1 << 20) stack = 1 << 20;
    u32 s = vm_alloc(0, stack), tib = galloc(0x1000);
    if (!s) fatal("no memory for a thread");
    if (!peb) peb = galloc(0x1000);
    c->M = M; c->T = (u64)T; c->fcw = 0x37f; c->mxcsr = 0x1f80;
    c->fp = c->fpstack + 2048;
    c->fs = tib;
    c->tid = next_tid; next_tid += 4;
    w32(tib, 0xffffffff); w32(tib + 4, s + stack); w32(tib + 8, s); w32(tib + 0x18, tib);
    w32(tib + 0x20, 0x1000); w32(tib + 0x24, c->tid); w32(tib + 0x30, peb);
    u32 tls = galloc(4 * 64);
    w32(tib + 0x2c, tls);
    int k = 0;
    for (Module *m = modules; m->name; m++) if (m->tls && m->state) {     // the program's thread-local data
        u32 d = m->tls, lo = r32(d), n = r32(d + 4) - lo, b = galloc(n + r32(d + 16) + 16);
        memcpy(M + b, M + lo, n);
        w32(r32(d + 8), k); w32(tls + 4 * k++, b);
    }
    c->r[4] = s + stack - 256;
    return c;
}
void ctx_free(Ctx *c) { vm_free(r32(c->fs + 8)); gfree(r32(c->fs + 0x2c)); gfree(c->fs); free(c); }

// ---------------------------------------------------------------- modules
static u8 *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); *n = ftell(f); rewind(f);
    u8 *b = malloc(*n);
    if (fread(b, 1, *n, f) != *n) { free(b); b = NULL; }
    fclose(f);
    return b;
}
Module *module_at(u32 a) { for (Module *m = modules; m->name; m++) if (m->state && a - m->base < m->size) return m; return NULL; }
const char *where(u32 a) {
    static __thread char b[4][96]; static __thread int k;
    char *s = b[k++ & 3];
    Module *m = module_at(a);
    if (m) snprintf(s, 96, "%s!%08x", m->name, a - m->base + (m->want ? 0 : m->base));
    else if (a >= THUNKS && a < THUNKS + 16u * nthunks) snprintf(s, 96, "host %s", thunk_name(a));
    else snprintf(s, 96, "%08x", a);
    return s;
}
u32 module_proc(Module *m, const char *name) {
    if (!m->exports) return 0;
    u32 e = m->exports, nf = r32(e + 20), n = r32(e + 24), f = m->base + r32(e + 28), na = m->base + r32(e + 32), oa = m->base + r32(e + 36);
    u32 k;
    if ((u64)name < 0x10000) { k = (u32)(u64)name - r32(e + 16); return k < nf ? m->base + r32(f + 4 * k) : 0; }
    u32 lo = 0, hi = n;                                   // sorted by name
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        int d = strcmp(name, S(m->base + r32(na + 4 * mid)));
        if (!d) return m->base + r32(f + 4 * r16(oa + 2 * mid));
        if (d < 0) hi = mid; else lo = mid + 1;
    }
    return 0;
}
Module *start_order[64]; int nstart;
static u32 missing_fn(Ctx *c, u32 *a) { fatal("%s is not there yet (called from %s)", thunk_name(c->last_api), where(r32(c->r[4]))); }

static void bind_imports(Module *m) {
    u32 pe = m->base + r32(m->base + 0x3c), d = r32(pe + 24 + 96 + 8);
    if (!d) return;
    for (d += m->base; r32(d + 12); d += 20) {
        char dll[64];
        snprintf(dll, sizeof dll, "%s", S(m->base + r32(d + 12)));
        for (char *p = dll; *p; p++) *p = tolower(*p);
        Module *from = module_load(strcmp(dll, "msvcrt.dll") ? dll : "msvcr71.dll");
        u32 n = m->base + (r32(d) ? r32(d) : r32(d + 16)), slot = m->base + r32(d + 16);
        for (; r32(n); n += 4, slot += 4) {
            u32 v = r32(n), t = 0;
            char o[16]; const char *name;
            if (v >> 31) { snprintf(o, sizeof o, "#%u", v & 0xffff); name = o; } else name = S(m->base + v + 2);
            if (!strcmp(dll, "wsock32.dll") && v >> 31 && (v & 0xffff) - 10 < 3) name = (const char *[]){"#11", "#12", "#10"}[(v & 0xffff) - 10];   // the others agree with ws2_32
            if (from) t = module_proc(from, v >> 31 ? (char *)(u64)(v & 0xffff) : name);
            if (!t) t = api_addr(dll, name);
            if (!t && from) t = api_addr("msvcr71", name);
            if (!t) {
                char *s; asprintf(&s, "%s!%s", dll, name);
                t = thunk(s, 0, missing_fn);
                if (env("CIV_MISSING")) logf_("[import] %s: %s", m->name, s);
            }
            w32(slot, t);
        }
    }
}
static bool same_file(const char *file, const char *name) {       // a mod's own game library is one of several with that name
    char want[2048], have[2048]; struct stat a, b;
    host_path(name, want, sizeof want); snprintf(have, sizeof have, "%s/%s", game_dir, file);
    return !stat(want, &a) && !stat(have, &b) && a.st_ino == b.st_ino && a.st_dev == b.st_dev;
}
// A graphics add-on is used if it is on, and the file is still the one that was translated.
static bool addon_usable(const char *path, const u8 *f, size_t n) {
    extern const char addon_hash[]; char off[2048]; snprintf(off, sizeof off - 12, "%s", path); char *s = strrchr(off, '/'); if (s) strcpy(s, "/.addon/off");
    if (!access(off, F_OK)) { logf_("[addon] off"); return false; }
    u8 h[32]; char t[65]; CC_SHA256(f, (CC_LONG)n, h); for (int k = 0; k < 32; k++) snprintf(t + 2 * k, 3, "%02x", h[k]);
    bool same = !strcmp(t, addon_hash); logf_(same ? "[addon] on" : "[addon] the file has changed: build the game again to use it"); return same;
}
Module *module_load(const char *name) {
    char low[128];
    const char *s = strrchr(name, '\\'); s = s ? s + 1 : name;
    snprintf(low, sizeof low - 4, "%s", s);
    for (char *p = low; *p; p++) *p = tolower(*p);
    if (!strchr(low, '.')) strcat(low, ".dll");
    Module *m = modules;
    for (; m->name; m++) if (!strcmp(m->name, low)) { if (m->state) return m; if (!strcmp(low, "cvgamecoredll.dll") && !same_file(m->file, name)) continue; break; }
    if (!m->name) return NULL;
    if (m->state) return m;
    static bool addon_out; if (addon_out && !strcmp(low, "d3d9.dll")) return NULL;
    char path[2048]; size_t n;
    snprintf(path, sizeof path, "%s/%s", game_dir, m->file);
    u8 *f = slurp(path, &n);
    if (!f) { logf_("[module] cannot read %s", path); return NULL; }
    if (!strcmp(low, "d3d9.dll") && !addon_usable(path, f, n)) { free(f); addon_out = true; return NULL; }
    u32 pe = *(u32 *)(f + 0x3c), ns = *(u16 *)(f + pe + 6), o = pe + 24, sec = o + *(u16 *)(f + pe + 20), orig = *(u32 *)(f + o + 28);
    m->base = m->want ? m->want : orig;
    m->size = *(u32 *)(f + o + 56);
    if (m->base != (u32)m->table[1]) fatal("%s: translated for %08x, not %08x", m->name, (u32)m->table[1], m->base);
    for (u32 k = m->base >> 16; k <= (m->base + m->size - 1) >> 16; k++) units[k] = 1;
    memcpy(M + m->base, f, 0x1000);
    for (u32 k = 0; k < ns; k++) {
        u32 *h = (u32 *)(f + sec + 40 * k + 8), c = h[2] < m->size - h[1] ? h[2] : m->size - h[1];
        if (h[0] && h[0] < c) c = (h[0] + 0xfff & ~0xfffu) < c ? h[0] + 0xfff & ~0xfffu : c;
        if (h[3] + (u64)c <= n) memcpy(M + m->base + h[1], f + h[3], c);
    }
    free(f);
    pe += m->base; o += m->base;
    u32 delta = m->base - orig;
    if (delta) for (u32 r = m->base + r32(o + 96 + 40), end = r + r32(o + 100 + 40); r < end && r32(r + 4); r += r32(r + 4))
        for (u32 k = 8; k < r32(r + 4); k += 2) if (r16(r + k) >> 12 == 3) { u32 a = m->base + r32(r) + (r16(r + k) & 0xfff); w32(a, r32(a) + delta); }
    m->entry = r32(o + 16) ? m->base + r32(o + 16) : 0;
    m->exports = r32(o + 96) ? m->base + r32(o + 96) : 0;
    m->rsrc = r32(o + 112) ? m->base + r32(o + 112) : 0;
    m->tls = r32(o + 168) ? m->base + r32(o + 168) : 0;
    for (u64 k = 0; k < m->table[0]; k++) T[(u32)m->table[2 + 2 * k]] = (i32)((char *)m->table[3 + 2 * k] - rt_base);
    m->state = 1;
    bind_imports(m);
    if (cur && m != modules && m->entry) { m->state = 2; guest_call(m->entry, 3, m->base, 1, 0); }
    else if (m != modules && m->entry) start_order[nstart++] = m;
    return m;
}
void modules_start(void) { for (int k = 0; k < nstart; k++) { start_order[k]->state = 2; guest_call(start_order[k]->entry, 3, start_order[k]->base, 1, 1); } }

// the guest function whose translation holds a host address, for messages
const char *host_where(void *pc) {
    static char b[128];
    i64 want = (char *)pc - rt_base, best = INT64_MIN; u32 at = 0;
    for (Module *m = modules; m->name; m++) if (m->state) for (u64 k = 0; k < m->table[0]; k++) { i64 h = (char *)m->table[3 + 2 * k] - rt_base; if (h <= want && h > best) { best = h; at = (u32)m->table[2 + 2 * k]; } }
    snprintf(b, sizeof b, "the translation of %s + %lld", where(at), want - best);
    return b;
}

void backtrace_guest(Ctx *c) {
    fprintf(stderr, "  eax %08x ecx %08x edx %08x ebx %08x esp %08x ebp %08x esi %08x edi %08x\n", c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], c->r[5], c->r[6], c->r[7]);
    u32 top = r32(c->fs + 4);
    int n = 0;
    for (u32 p = c->r[4] & ~3u; p < top && n < 40 && p > UNIT; p += 4) {
        u32 v = r32(p);
        Module *m = module_at(v);
        if (!m || v < m->base + 0x1000) continue;
        bool call = M[v - 5] == 0xe8 || (M[v - 6] == 0xff && M[v - 5] == 0x15) || (M[v - 2] == 0xff && (M[v - 1] & 0x38) == 0x10) || (M[v - 3] == 0xff && (M[v - 2] & 0x38) == 0x10) || (M[v - 6] == 0xff && (M[v - 5] & 0x38) == 0x10);
        if (call && v < m->base + m->size) { fprintf(stderr, "  %08x: %s\n", p, where(v)); n++; }
    }
}

void guest_init(void) {
    if (env("CIV_TRACE")) trace = atoi(env("CIV_TRACE"));
    mem_init();
    for (Module *m = modules; m->name; m++) if (m->want) for (u32 k = 0; k < 0x40; k++) if (!units[(m->want >> 16) + k]) units[(m->want >> 16) + k] = 0;
}
