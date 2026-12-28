// SPDX-License-Identifier: GPL-3.0-or-later
// The runtime under the translated program: guest memory, functions the guest can call, calls into the guest, threads.
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../recomp/ctx.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef uint32_t u32; typedef uint16_t u16; typedef uint8_t u8; typedef uint64_t u64; typedef int32_t i32; typedef int64_t i64;

extern u8 *M;                                  // guest address a lies at M + a; M is a multiple of 4 GB
static inline u32 r32(u32 a) { u32 v; memcpy(&v, M + a, 4); return v; }
static inline u16 r16(u32 a) { u16 v; memcpy(&v, M + a, 2); return v; }
static inline u64 r64(u32 a) { u64 v; memcpy(&v, M + a, 8); return v; }
static inline float rf(u32 a) { float v; memcpy(&v, M + a, 4); return v; }
static inline void w32(u32 a, u32 v) { memcpy(M + a, &v, 4); }
static inline void w16(u32 a, u16 v) { memcpy(M + a, &v, 2); }
static inline void w64(u32 a, u64 v) { memcpy(M + a, &v, 8); }
static inline void wf(u32 a, float v) { memcpy(M + a, &v, 4); }
static inline void *P(u32 a) { return a ? M + a : NULL; }
static inline char *S(u32 a) { return a ? (char *)M + a : NULL; }
static inline u32 G(const void *p) { return p ? (u32)((const u8 *)p - M) : 0; }
static inline float F(u32 bits) { float f; memcpy(&f, &bits, 4); return f; }
static inline u32 FB(float f) { u32 b; memcpy(&b, &f, 4); return b; }

// ---- functions the guest calls. a[0].. are its stack arguments; the result goes to eax. n: words popped (0 for cdecl).
typedef u32 (*HostFn)(Ctx *c, u32 *a);
typedef struct Api { const char *dll, *name; int n; HostFn fn; u32 addr, count; struct Api *next; } Api;
void api_add(Api *);
u32 api_addr(const char *dll, const char *name);          // 0: unknown. dll may be NULL
u32 thunk(const char *name, int n, HostFn fn);            // a new guest address for fn
const char *thunk_name(u32 addr);
#define API(DLL, NAME, N)                                                                                     \
    static u32 DLL##_##NAME(Ctx *c, u32 *a);                                                                  \
    __attribute__((constructor)) static void reg_##DLL##_##NAME(void) {                                       \
        static Api x = {#DLL, #NAME, N, DLL##_##NAME}; api_add(&x); }                                         \
    static u32 DLL##_##NAME(Ctx *c, u32 *a)
void hook(u32 addr, const char *name, int n, HostFn fn);  // in place of a function given to x86a64 with --hook

// ---- calls into the guest
extern __thread Ctx *cur;
u32 guest_call(u32 addr, int n, ...);                     // u32 arguments; stdcall or cdecl
u32 guest_callv(u32 addr, int n, const u32 *args);
u32 guest_method(u32 obj, int slot, int n, ...);          // COM: obj is passed first and not counted in n

// ---- memory
void mem_init(void);
u32 galloc(u32 size);                                     // zeroed, 16-byte aligned
void gfree(u32 a);
u32 gsize(u32 a);
u32 grealloc(u32 a, u32 size);
u32 gstr(const char *s);                                  // a copy that is never freed
u32 vm_alloc(u32 at, u32 size);                           // whole 64 KB units, zeroed; 0: none
void vm_free(u32 a);

// ---- modules
typedef struct Module {
    const char *name;                                     // lower case, as in imports: "python24.dll"
    const char *file;                                     // relative to the game's folder
    u32 want;                                             // base; 0: the file's own
    const u64 *table;                                     // from x86a64
    u32 base, size, entry, exports, rsrc, tls;
    int state;
} Module;
extern Module modules[];                                  // generated for each game; ends with name NULL
Module *module_load(const char *name);                    // NULL: not one of ours
Module *module_at(u32 addr);
u32 module_proc(Module *m, const char *name);             // name or, below 64 K, an ordinal
void modules_start(void);
const char *host_where(void *pc);
const char *where(u32 addr);                              // "name+offset" (static buffer)

// ---- threads. One guest thread runs at a time; host code that waits lets go of the lock.
void guest_init(void);
Ctx *ctx_new(u32 stack);
void ctx_free(Ctx *);
void guest_lock(void);
void guest_unlock(void);
void guest_run_main(void);
#define UNLOCKED(...) do { guest_unlock(); __VA_ARGS__; guest_lock(); } while (0)

// ---- exceptions
void raise_exception(Ctx *c, u32 code, u32 flags, u32 n, const u32 *args);

// ---- messages
extern int trace;                                         // CIV_TRACE=1: every call of a host function
void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
__attribute__((noreturn)) void fatal(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void backtrace_guest(Ctx *c);
const char *env(const char *name);
extern char game_dir[1024], data_dir[1024];               // the installed game; saves and settings
#ifdef __cplusplus
}
#endif
