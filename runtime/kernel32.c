// SPDX-License-Identifier: GPL-3.0-or-later
// kernel32: files, threads and what they wait for, time, memory, modules, resources.
#include "win.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

void set_error(Ctx *c, u32 e) { w32(c->fs + 0x34, e); }
API(kernel32, GetLastError, 0) { return r32(c->fs + 0x34); }
API(kernel32, SetLastError, 1) { set_error(c, a[0]); return 0; }

// ---------------------------------------------------------------- paths. win_dir is the game's folder, C:\Users\Player the player's.
static char cwd[512];
char win_exe[512], win_dir[128] = "C:\\Sid Meier's Civilization 4";
void path_init(const char *d) { snprintf(cwd, sizeof cwd, "%s", d); }
char *full_win(const char *p, char *out, size_t n) {
    char t[1100];
    if (isalpha((u8)p[0]) && p[1] == ':') { if (p[2] == '\\' || p[2] == '/') snprintf(t, sizeof t, "%s", p); else snprintf(t, sizeof t, "%s\\%s", cwd, p + 2); }
    else if (p[0] == '\\' || p[0] == '/') { if (!strncmp(p, "\\\\?\\", 4)) return full_win(p + 4, out, n); snprintf(t, sizeof t, "C:%s", p); }
    else snprintf(t, sizeof t, "%s\\%s", cwd, p);
    char *seg[128]; int k = 0; char *save, *s = strtok_r(t + 2, "\\/", &save);
    for (; s && k < 128; s = strtok_r(NULL, "\\/", &save)) {
        if (!strcmp(s, ".")) continue;
        if (!strcmp(s, "..")) { if (k) k--; continue; }
        seg[k++] = s;
    }
    size_t o = snprintf(out, n, "%c:", toupper(t[0]));
    for (int j = 0; j < k && o < n; j++) o += snprintf(out + o, n - o, "\\%s", seg[j]);
    if (!k) snprintf(out + o, n - o, "\\");
    return out;
}
char *host_path(const char *p, char *out, size_t n) {
    char w[1100];
    full_win(p, w, sizeof w);
    const char *root = data_dir, *rest = w + 2; const char *mid = "/Drive";
    size_t g = strlen(win_dir);
    if (!strncasecmp(w, win_dir, g) && (w[g] == '\\' || !w[g])) { root = game_dir; rest = w + g; mid = ""; }
    else if (!strncasecmp(w, "C:\\Users\\Player", 15) && (w[15] == '\\' || !w[15])) { rest = w + 15; mid = ""; }
    size_t o = snprintf(out, n, "%s%s", root, mid);
    for (; *rest && o + 1 < n; rest++) out[o++] = *rest == '\\' ? '/' : *rest;
    while (o > 1 && (out[o - 1] == '/' || out[o - 1] == '.' || out[o - 1] == ' ')) o--;       // as Windows: "name." is "name"
    out[o] = 0;
    return out;
}
static __thread char pb[4][1200]; static __thread int pk;
// An empty name names nothing, not the current folder: the games ask for "" and go on looking for a scenario when it isn't there.
static char *host_name(const char *p) { char *o = pb[pk++ & 3]; if (!*p) { *o = 0; return o; } return host_path(p, o, 1200); }
static char *HA(u32 p) { char t[1024]; return host_name(utf8_a(S(p), t, sizeof t)); }
static char *HW(u32 p) { char t[1024]; return host_name(utf8_w(P(p), t, sizeof t)); }
static u32 fail(Ctx *c, u32 r) {
    int e = errno;
    set_error(c, e == ENOENT ? 2 : e == ENOTDIR ? 3 : e == EACCES || e == EPERM || e == EISDIR ? 5 : e == EEXIST ? 183 : e == ENOSPC ? 112 : e == ENOTEMPTY ? 145 : 31);
    return r;
}

// ---------------------------------------------------------------- objects
static KObj *objs[65536]; static u32 obj_hint = 1;
static pthread_mutex_t ol = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t oc = PTHREAD_COND_INITIALIZER;
u32 kobj_new(KType t, KObj **o) {
    KObj *k = calloc(1, sizeof *k);
    k->type = t; k->refs = 1; k->fd = -1;
    pthread_mutex_lock(&ol);
    u32 h = obj_hint;
    while (objs[h]) h = h % 65535 + 1;
    objs[h] = k; obj_hint = h % 65535 + 1;
    pthread_mutex_unlock(&ol);
    if (o) *o = k;
    return h * 4;
}
KObj *kobj(u32 h) { return h && !(h & 3) && h < 65536 * 4 ? objs[h / 4] : NULL; }
static void drop(KObj *o) {
    if (--o->refs) return;
    if (o->fd >= 0) close(o->fd);
    for (int k = 0; k < o->n; k++) free(o->names[k]);
    free(o->names); free(o->dir); free(o->path);
    if (o->type != K_THREAD) free(o);
}
API(kernel32, CloseHandle, 1) {
    KObj *o = kobj(a[0]);
    if (!o) { set_error(c, 6); return 0; }
    pthread_mutex_lock(&ol); objs[a[0] / 4] = NULL; pthread_mutex_unlock(&ol);
    drop(o); return 1;
}
API(kernel32, DuplicateHandle, 7) {
    KObj *o = kobj(a[1]); u32 n = a[1];
    if (o) { o->refs++; pthread_mutex_lock(&ol); u32 h = obj_hint; while (objs[h]) h = h % 65535 + 1; objs[h] = o; obj_hint = h % 65535 + 1; pthread_mutex_unlock(&ol); n = 4 * h; }
    if (a[3]) w32(a[3], n);
    return 1;
}
void kernel_wake(void) { pthread_mutex_lock(&ol); pthread_cond_broadcast(&oc); pthread_mutex_unlock(&ol); }
static bool ready(KObj *o, u32 tid) {
    switch (o->type) {
    case K_EVENT: return o->set;
    case K_MUTEX: return !o->count || o->owner == tid;
    case K_SEM: return o->count > 0;
    case K_THREAD: return o->done;
    case K_NEVER: return false;
    default: return true;
    }
}
static void take(KObj *o, u32 tid) {
    if (o->type == K_EVENT && !o->manual) o->set = false;
    else if (o->type == K_MUTEX) { o->owner = tid; o->count++; }
    else if (o->type == K_SEM) o->count--;
}
static struct timespec until(u32 ms) {
    struct timespec t; clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += ms / 1000; t.tv_nsec += (ms % 1000) * 1000000L;
    if (t.tv_nsec >= 1000000000) { t.tv_sec++; t.tv_nsec -= 1000000000; }
    return t;
}
u32 wait_objects(Ctx *c, int n, const u32 *h, bool all, u32 ms, bool (*wake)(void)) {
    KObj *o[64];
    if (n > 64) n = 64;
    for (int k = 0; k < n; k++) {
        o[k] = kobj(h[k]);
        if (!o[k]) { if (h[k] == 0xffffffff || h[k] == 0xfffffffe) { static KObj never = {K_NEVER, 1}; o[k] = &never; } else { set_error(c, 6); return INVALID; } }
        o[k]->refs++;
    }
    struct timespec end = until(ms);
    u32 r = WAIT_TIMEOUT_; bool let = false;
    pthread_mutex_lock(&ol);
    for (;;) {
        int got = -1, cnt = 0;
        for (int k = 0; k < n; k++) if (ready(o[k], c->tid)) { cnt++; if (got < 0) got = k; }
        if (all ? n && cnt == n : cnt > 0) {
            if (all) { for (int k = 0; k < n; k++) take(o[k], c->tid); got = 0; } else take(o[got], c->tid);
            r = got; break;
        }
        if (wake && wake()) { r = n; break; }
        if (!ms) break;
        if (!let) { guest_unlock(); let = true; }
        if (ms == INFINITE_) pthread_cond_wait(&oc, &ol);
        else if (pthread_cond_timedwait(&oc, &ol, &end) == ETIMEDOUT) ms = 0;
    }
    for (int k = 0; k < n; k++) if (o[k]->type != K_NEVER || o[k]->refs > 1) o[k]->refs--;
    pthread_mutex_unlock(&ol);
    if (let) guest_lock();
    return r;
}
API(kernel32, WaitForSingleObject, 2) { return wait_objects(c, 1, a, true, a[1], NULL); }
API(kernel32, WaitForSingleObjectEx, 3) { return wait_objects(c, 1, a, true, a[1], NULL); }
API(kernel32, WaitForMultipleObjects, 4) { return wait_objects(c, a[0], P(a[1]), a[2], a[3], NULL); }
API(kernel32, CreateEventA, 4) { KObj *o; u32 h = kobj_new(K_EVENT, &o); o->manual = a[1]; o->set = a[2]; set_error(c, 0); return h; }
API(kernel32, CreateEventW, 4) { return kernel32_CreateEventA(c, a); }
static u32 signal_(u32 h, bool v) { KObj *o = kobj(h); if (!o) return 0; pthread_mutex_lock(&ol); o->set = v; if (v) pthread_cond_broadcast(&oc); pthread_mutex_unlock(&ol); return 1; }
API(kernel32, SetEvent, 1) { return signal_(a[0], true); }
API(kernel32, ResetEvent, 1) { return signal_(a[0], false); }
API(kernel32, CreateMutexA, 3) { KObj *o; u32 h = kobj_new(K_MUTEX, &o); if (a[1]) { o->count = 1; o->owner = c->tid; } set_error(c, 0); return h; }
API(kernel32, ReleaseMutex, 1) { KObj *o = kobj(a[0]); if (!o || o->owner != c->tid || !o->count) return 0; pthread_mutex_lock(&ol); if (!--o->count) { o->owner = 0; pthread_cond_broadcast(&oc); } pthread_mutex_unlock(&ol); return 1; }
API(kernel32, CreateSemaphoreA, 4) { KObj *o; u32 h = kobj_new(K_SEM, &o); o->count = a[1]; o->max = a[2]; set_error(c, 0); return h; }
API(kernel32, CreateSemaphoreW, 4) { return kernel32_CreateSemaphoreA(c, a); }
API(kernel32, ReleaseSemaphore, 3) {
    KObj *o = kobj(a[0]); if (!o) return 0;
    if (a[2]) w32(a[2], o->count);
    if (o->count + a[1] > o->max) { set_error(c, 298); return 0; }
    pthread_mutex_lock(&ol); o->count += a[1]; pthread_cond_broadcast(&oc); pthread_mutex_unlock(&ol); return 1;
}
// CRITICAL_SECTION: +4 lock count, +8 recursion, +12 owner, +16 semaphore (here: threads that wait)
API(kernel32, InitializeCriticalSection, 1) { memset(P(a[0]), 0, 24); w32(a[0] + 4, INVALID); return 0; }
API(kernel32, InitializeCriticalSectionAndSpinCount, 2) { memset(P(a[0]), 0, 24); w32(a[0] + 4, INVALID); return 1; }
API(kernel32, DeleteCriticalSection, 1) { memset(P(a[0]), 0, 24); return 0; }
API(kernel32, TryEnterCriticalSection, 1) {
    u32 s = a[0], o = r32(s + 12);
    if (o && o != c->tid) return 0;
    w32(s + 12, c->tid); w32(s + 8, r32(s + 8) + 1); w32(s + 4, r32(s + 4) + 1); return 1;
}
API(kernel32, EnterCriticalSection, 1) {
    u32 s = a[0];
    if (kernel32_TryEnterCriticalSection(c, a)) return 0;
    w32(s + 16, r32(s + 16) + 1);
    while (r32(s + 12)) {                                    // the owner needs the guest lock to leave, so nothing is missed
        pthread_mutex_lock(&ol); guest_unlock();
        struct timespec e = until(50); pthread_cond_timedwait(&oc, &ol, &e);
        pthread_mutex_unlock(&ol); guest_lock();
    }
    w32(s + 16, r32(s + 16) - 1);
    return kernel32_TryEnterCriticalSection(c, a), 0;
}
API(kernel32, LeaveCriticalSection, 1) {
    u32 s = a[0], n = r32(s + 8);
    if (n) { w32(s + 8, n - 1); w32(s + 4, r32(s + 4) - 1); }
    if (n <= 1) { w32(s + 12, 0); if (r32(s + 16)) kernel_wake(); }
    return 0;
}
API(kernel32, InterlockedIncrement, 1) { u32 v = r32(a[0]) + 1; w32(a[0], v); return v; }
API(kernel32, InterlockedDecrement, 1) { u32 v = r32(a[0]) - 1; w32(a[0], v); return v; }
API(kernel32, InterlockedExchange, 2) { u32 v = r32(a[0]); w32(a[0], a[1]); return v; }
API(kernel32, InterlockedExchangeAdd, 2) { u32 v = r32(a[0]); w32(a[0], v + a[1]); return v; }
API(kernel32, InterlockedCompareExchange, 3) { u32 v = r32(a[0]); if (v == a[2]) w32(a[0], a[1]); return v; }

// ---------------------------------------------------------------- threads
static void *thread_main(void *p) {
    KObj *o = p;
    guest_lock();
    cur = o->ctx;
    while (o->suspended) { guest_unlock(); usleep(1000); guest_lock(); }
    for (Module *m = modules; m->name; m++) if (m->state == 2) guest_call(m->entry, 3, m->base, 2, 0);
    o->exit = guest_call(o->start, 1, o->param);
    for (Module *m = modules; m->name; m++) if (m->state == 2) guest_call(m->entry, 3, m->base, 3, 0);
    pthread_mutex_lock(&ol); o->done = true; pthread_cond_broadcast(&oc); pthread_mutex_unlock(&ol);
    Ctx *c = cur; cur = NULL; ctx_free(c);
    guest_unlock();
    return NULL;
}
API(kernel32, CreateThread, 6) {
    KObj *o; u32 h = kobj_new(K_THREAD, &o);
    o->refs++;
    o->start = a[2]; o->param = a[3]; o->suspended = a[4] & 4; o->exit = 259;
    o->ctx = ctx_new(a[1]); o->tid = o->ctx->tid; o->ctx->thread = o;
    if (a[5]) w32(a[5], o->tid);
    pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 32 << 20); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&o->th, &at, thread_main, o)) fatal("cannot start a thread");
    return h;
}
API(kernel32, ExitThread, 1) {
    KObj *o = c->thread;
    if (!o) fatal("the main thread ended itself");
    for (Module *m = modules; m->name; m++) if (m->state == 2) guest_call(m->entry, 3, m->base, 3, 0);
    pthread_mutex_lock(&ol); o->exit = a[0]; o->done = true; pthread_cond_broadcast(&oc); pthread_mutex_unlock(&ol);
    cur = NULL; ctx_free(c); guest_unlock();
    pthread_exit(NULL);
}
API(kernel32, ResumeThread, 1) { KObj *o = kobj(a[0]); if (!o) return INVALID; bool s = o->suspended; o->suspended = false; return s; }
API(kernel32, SuspendThread, 1) { return 0; }
API(kernel32, TerminateThread, 2) { KObj *o = kobj(a[0]); logf_("[thread] TerminateThread left alone"); if (o) { pthread_mutex_lock(&ol); o->done = true; pthread_cond_broadcast(&oc); pthread_mutex_unlock(&ol); } return 1; }
API(kernel32, GetExitCodeThread, 2) { KObj *o = kobj(a[0]); if (!o) return 0; w32(a[1], o->done ? o->exit : 259); return 1; }
API(kernel32, SetThreadPriority, 2) { return 1; }
API(kernel32, GetThreadPriority, 1) { return 0; }
API(kernel32, SetThreadAffinityMask, 2) { return 1; }
API(kernel32, GetCurrentThread, 0) { return 0xfffffffe; }
API(kernel32, GetCurrentThreadId, 0) { return c->tid; }
API(kernel32, GetCurrentProcess, 0) { return INVALID; }
API(kernel32, GetCurrentProcessId, 0) { return 0x1000; }
API(kernel32, SetPriorityClass, 2) { return 1; }
API(kernel32, GetThreadContext, 2) { return 0; }
API(kernel32, Sleep, 1) { if (a[0]) UNLOCKED(usleep(a[0] > 1000000 ? 1000000000 : a[0] * 1000)); else UNLOCKED(sched_yield()); return 0; }
API(kernel32, SleepEx, 2) { return kernel32_Sleep(c, a); }
API(kernel32, DisableThreadLibraryCalls, 1) { return 1; }
#define TLS(k) (c->fs + 0xe10 + 4 * (k))
static u8 tls_used[64];
API(kernel32, TlsAlloc, 0) { for (int k = 0; k < 64; k++) if (!tls_used[k]) { tls_used[k] = 1; w32(TLS(k), 0); return k; } return INVALID; }
API(kernel32, TlsFree, 1) { if (a[0] < 64) tls_used[a[0]] = 0; return 1; }
API(kernel32, TlsGetValue, 1) { set_error(c, 0); return a[0] < 64 ? r32(TLS(a[0])) : 0; }
API(kernel32, TlsSetValue, 2) { if (a[0] < 64) w32(TLS(a[0]), a[1]); return a[0] < 64; }

// ---------------------------------------------------------------- the process
API(kernel32, ExitProcess, 1) { logf_("[exit] %d", a[0]); mac_quit(a[0]); return 0; }
API(kernel32, TerminateProcess, 2) { if (a[0] == INVALID) { logf_("[exit] terminated: %d", a[1]); mac_quit(a[1]); } return 1; }
API(kernel32, GetExitCodeProcess, 2) { w32(a[1], 259); return 1; }
API(kernel32, SetUnhandledExceptionFilter, 1) { return 0; }
API(kernel32, UnhandledExceptionFilter, 1) { u32 r = r32(a[0]); fatal("unhandled exception %08x at %s", r32(r), where(r32(r + 12))); }
API(kernel32, IsDebuggerPresent, 0) { return 0; }
API(kernel32, OutputDebugStringA, 1) { logf_("[debug] %.400s", S(a[0])); return 0; }
API(kernel32, OutputDebugStringW, 1) { char t[512]; logf_("[debug] %s", utf8_w(P(a[0]), t, sizeof t)); return 0; }
API(kernel32, DebugBreak, 0) { fatal("DebugBreak"); }
API(kernel32, SetErrorMode, 1) { return 0; }
API(kernel32, SetConsoleCtrlHandler, 2) { return 1; }
API(kernel32, Beep, 2) { return 1; }
static u32 cmdline, environment;
extern char guest_args[1024];
API(kernel32, GetCommandLineA, 0) { if (!cmdline) { char t[1600]; snprintf(t, sizeof t, "\"%s\"%s%s", win_exe, *guest_args ? " " : "", guest_args); cmdline = gstr(t); } return cmdline; }
API(kernel32, GetCommandLineW, 0) { static u32 w; if (!w) { char *s = S(kernel32_GetCommandLineA(c, a)); w = galloc(2 * (u32)strlen(s) + 2); put_w(s, P(w), (u32)strlen(s) + 1); } return w; }
static const char envs[] = "OS=Windows_NT\0PATH=C:\\Windows\0SystemDrive=C:\0SystemRoot=C:\\Windows\0TEMP=C:\\Users\\Player\\Temp\0TMP=C:\\Users\\Player\\Temp\0USERNAME=Player\0USERPROFILE=C:\\Users\\Player\0windir=C:\\Windows\0";
API(kernel32, GetEnvironmentStrings, 0) { if (!environment) { environment = galloc(sizeof envs); memcpy(P(environment), envs, sizeof envs); } return environment; }
API(kernel32, GetEnvironmentStringsA, 0) { return kernel32_GetEnvironmentStrings(c, a); }
API(kernel32, GetEnvironmentStringsW, 0) { static u32 w; if (!w) { w = galloc(2 * sizeof envs); for (u32 k = 0; k < sizeof envs; k++) w16(w + 2 * k, (u8)envs[k]); } return w; }
API(kernel32, FreeEnvironmentStringsA, 1) { return 1; }
API(kernel32, FreeEnvironmentStringsW, 1) { return 1; }
static const char *getenv_(const char *n) { for (const char *e = envs; *e; e += strlen(e) + 1) { size_t l = strlen(n); if (!strncasecmp(e, n, l) && e[l] == '=') return e + l + 1; } return NULL; }
API(kernel32, GetEnvironmentVariableA, 3) { const char *v = getenv_(S(a[0])); if (!v) { set_error(c, 203); return 0; } u32 n = (u32)strlen(v); if (n + 1 > a[2]) return n + 1; strcpy(S(a[1]), v); return n; }
API(kernel32, SetEnvironmentVariableA, 2) { return 1; }
API(kernel32, SetEnvironmentVariableW, 2) { return 1; }
static u32 expand(const char *s, char *o, u32 n) {
    u32 k = 0; char b[2048];
    while (*s && k < 2000) {
        const char *e;
        if (*s == '%' && (e = strchr(s + 1, '%'))) { char v[128]; snprintf(v, sizeof v, "%.*s", (int)(e - s - 1), s + 1); const char *x = getenv_(v); if (x) { k += snprintf(b + k, 2047 - k, "%s", x); s = e + 1; continue; } }
        b[k++] = *s++;
    }
    b[k++] = 0;
    if (k <= n) memcpy(o, b, k);
    return k;
}
API(kernel32, ExpandEnvironmentStringsA, 3) { return expand(S(a[0]), S(a[1]), a[2]); }
API(kernel32, ExpandEnvironmentStringsW, 3) { char s[1024], o[2048]; utf8_w(P(a[0]), s, sizeof s); expand(s, o, sizeof o); return put_w(o, P(a[1]), a[2]) + 1; }
API(kernel32, GetEnvironmentVariableW, 3) { char t[256]; const char *v = getenv_(utf8_w(P(a[0]), t, sizeof t)); if (!v) { set_error(c, 203); return 0; } u32 n = (u32)strlen(v); if (n + 1 > a[2]) return n + 1; return put_w(v, P(a[1]), a[2]); }
API(kernel32, EncodePointer, 1) { return a[0]; }
API(kernel32, DecodePointer, 1) { return a[0]; }
API(kernel32, InitializeSListHead, 1) { w64(a[0], 0); return 0; }
API(kernel32, InterlockedFlushSList, 1) { return __atomic_exchange_n((u32 *)P(a[0]), 0, __ATOMIC_SEQ_CST); }
API(kernel32, InitOnceBeginInitialize, 4) {               // 0 new, 1 someone is at it, 2 done
    u32 *o = P(a[0]), was = 0; if (a[3]) w32(a[3], 0);
    while (!__atomic_compare_exchange_n(o, &was, 1, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) { if (was == 2) { w32(a[2], 0); return 1; } if (a[1] & 1) return 0; was = 0; guest_unlock(); usleep(500); guest_lock(); }
    w32(a[2], 1); return 1;
}
API(kernel32, InitOnceComplete, 3) { __atomic_store_n((u32 *)P(a[0]), a[1] & 4 ? 0 : 2, __ATOMIC_SEQ_CST); return 1; }
API(kernel32, GetStartupInfoW, 1) { memset(P(a[0]), 0, 68); w32(a[0], 68); return 0; }
API(kernel32, GetStartupInfoA, 1) { memset(P(a[0]), 0, 68); w32(a[0], 68); return 0; }
API(kernel32, GetVersion, 0) { return 0x0a280105; }
API(kernel32, GetVersionExA, 1) { u32 p = a[0]; w32(p + 4, 5); w32(p + 8, 1); w32(p + 12, 2600); w32(p + 16, 2); strcpy(S(p + 20), "Service Pack 3"); if (r32(p) >= 156) { w16(p + 148, 3); w16(p + 150, 0); w16(p + 152, 0x100); M[p + 154] = 1; } return 1; }
API(kernel32, GetVersionExW, 1) { u32 p = a[0]; w32(p + 4, 5); w32(p + 8, 1); w32(p + 12, 2600); w32(p + 16, 2); put_w("Service Pack 3", P(p + 20), 128); return 1; }
API(kernel32, GetSystemInfo, 1) { u32 p = a[0]; memset(P(p), 0, 36); w32(p + 4, 4096); w32(p + 8, 0x10000); w32(p + 12, 0x7ffeffff); w32(p + 16, 1); w32(p + 20, 1); w32(p + 24, 586); w32(p + 28, 0x10000); w16(p + 32, 15); return 0; }
API(kernel32, IsProcessorFeaturePresent, 1) { return a[0] == 8; }   // the time stamp counter; no MMX, SSE, 3DNow!
API(kernel32, CreateProcessA, 10) {                       // the games start themselves again to load a mod
    const char *s = a[1] ? S(a[1]) : "", *own = strrchr(win_exe, '\\') + 1, *e = strcasestr(s, own);
    if (!e && !(a[0] && strcasestr(S(a[0]), own))) { logf_("[process] not started: %s", a[0] ? S(a[0]) : s); set_error(c, 2); return 0; }
    if (e) { s = e + strlen(own); if (*s == '"') s++; }
    while (*s == ' ') s++;
    logf_("[process] starts again with: %s", s); restart_with(s);
    if (a[9]) { KObj *o; u32 h = kobj_new(K_EVENT, &o), t = kobj_new(K_EVENT, &o); w32(a[9], h); w32(a[9] + 4, t); w32(a[9] + 8, 4096); w32(a[9] + 12, 4100); }
    return 1;
}
API(kernel32, CreateProcessW, 10) { set_error(c, 2); return 0; }

// ---------------------------------------------------------------- time
u64 now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
static u64 t0(void) { static u64 t; if (!t) t = now_ns() - 60000000000ull; return t; }     // as if switched on a minute earlier
u32 ticks(void) { u64 z = t0(); return (u32)((now_ns() - z) / 1000000); }
API(kernel32, GetTickCount, 0) { return ticks(); }
API(winmm, timeGetTime, 0) { return ticks(); }
API(winmm, timeBeginPeriod, 1) { return 0; }
API(winmm, timeEndPeriod, 1) { return 0; }
API(kernel32, QueryPerformanceCounter, 1) { u64 z = t0(); w64(a[0], (now_ns() - z) / 100); return 1; }
API(kernel32, QueryPerformanceFrequency, 1) { w64(a[0], 10000000); return 1; }
#define EPOCH 116444736000000000ull
static u64 unix_ft(struct timespec t) { return (u64)t.tv_sec * 10000000 + t.tv_nsec / 100 + EPOCH; }
static u64 now_ft(void) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); return unix_ft(t); }
static void ft_st(u64 f, u32 p, bool local) {
    time_t s = (time_t)((i64)(f - EPOCH) / 10000000); struct tm t;
    if (local) localtime_r(&s, &t); else gmtime_r(&s, &t);
    u16 v[8] = {t.tm_year + 1900, t.tm_mon + 1, t.tm_wday, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, f / 10000 % 1000};
    memcpy(P(p), v, 16);
}
API(kernel32, GetSystemTimeAsFileTime, 1) { w64(a[0], now_ft()); return 0; }
API(kernel32, GetSystemTime, 1) { ft_st(now_ft(), a[0], false); return 0; }
API(kernel32, GetLocalTime, 1) { ft_st(now_ft(), a[0], true); return 0; }
API(kernel32, SetLocalTime, 1) { return 0; }
API(kernel32, FileTimeToSystemTime, 2) { ft_st(r64(a[0]), a[1], false); return 1; }
API(kernel32, SystemTimeToFileTime, 2) { u16 v[8]; memcpy(v, P(a[0]), 16); struct tm t = {.tm_year = v[0] - 1900, .tm_mon = v[1] - 1, .tm_mday = v[3], .tm_hour = v[4], .tm_min = v[5], .tm_sec = v[6]}; w64(a[1], (u64)timegm(&t) * 10000000 + v[7] * 10000 + EPOCH); return 1; }
static i64 zone(u64 f) { time_t s = (time_t)((i64)(f - EPOCH) / 10000000); struct tm t; localtime_r(&s, &t); return t.tm_gmtoff * 10000000ll; }
API(kernel32, FileTimeToLocalFileTime, 2) { u64 f = r64(a[0]); w64(a[1], f + zone(f)); return 1; }
API(kernel32, LocalFileTimeToFileTime, 2) { u64 f = r64(a[0]); w64(a[1], f - zone(f)); return 1; }
API(kernel32, CompareFileTime, 2) { u64 x = r64(a[0]), y = r64(a[1]); return x < y ? -1 : x > y; }
API(kernel32, GetTimeZoneInformation, 1) { memset(P(a[0]), 0, 172); time_t n = time(NULL); struct tm t; localtime_r(&n, &t); i32 b = (i32)(-(t.tm_gmtoff - (t.tm_isdst > 0 ? 3600 : 0)) / 60); w32(a[0], b); w32(a[0] + 168, -60); put_w("Standard", P(a[0] + 4), 32); put_w("Daylight", P(a[0] + 88), 32); return t.tm_isdst > 0 ? 2 : 1; }
API(kernel32, GetProcessTimes, 5) { struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); w64(a[1], now_ft()); w64(a[2], 0); w64(a[3], 0); w64(a[4], (u64)t.tv_sec * 10000000 + t.tv_nsec / 100); return 1; }

// ---------------------------------------------------------------- memory
API(kernel32, VirtualAlloc, 4) {
    if (a[0]) { if (a[2] & 0x2000 && !(a[2] & 0x1000)) return vm_alloc(a[0], a[1]); return a[0]; }
    u32 r = vm_alloc(0, a[1]);
    if (!r) set_error(c, 8);
    return r;
}
API(kernel32, VirtualFree, 3) { if (a[2] & 0x8000) vm_free(a[0]); return 1; }
// Code that came in the games' files was translated beforehand, so changing its bytes would do nothing. Mods that patch the game while it
// runs are told no, as Windows can tell them, and leave the patch out; otherwise they would take it as done. Data can be changed.
static bool translated(u32 at) { Module *m = module_at(at); return m && (at & ~0xfffu) < m->base + 0x1000 + r32(m->base + r32(m->base + 0x3c) + 24 + 4); }
API(kernel32, VirtualProtect, 4) {
    bool code = translated(a[0]);
    if (code && a[2] & 0xcc) { static int n; if (n++ < 40) logf_("[patch] not made: %s, by %s", where(a[0]), where(r32(c->r[4]))); set_error(c, 5); return 0; }
    if (a[3]) w32(a[3], code ? 0x20 : 4);
    return 1;
}
API(kernel32, FlushInstructionCache, 3) { return 1; }
API(kernel32, VirtualQuery, 3) {
    u32 p = a[1], v = a[0] & ~0xfffu; memset(P(p), 0, 28);
    Module *m = module_at(a[0]);
    w32(p, v); w32(p + 4, m ? m->base : v & 0xffff0000); w32(p + 8, 4); w32(p + 12, m ? m->base + m->size - v : 0x1000); w32(p + 16, 0x1000);
    bool text = translated(a[0]);
    if (text) w32(p + 12, m->base + 0x1000 + (r32(m->base + r32(m->base + 0x3c) + 24 + 4) + 0xfff & ~0xfffu) - v);
    w32(p + 20, text ? 0x20 : 4); w32(p + 24, m ? 0x1000000 : 0x20000); return 28;
}
API(kernel32, GetProcessHeap, 0) { return 0x7770000; }
API(kernel32, HeapCreate, 3) { return 0x7770000; }
API(kernel32, HeapDestroy, 1) { return 1; }
API(kernel32, HeapAlloc, 3) { u32 r = galloc(a[2]); if (!r) set_error(c, 8); return r; }
API(kernel32, HeapReAlloc, 4) { return a[1] & 0x10 && a[3] > gsize(a[2]) ? 0 : grealloc(a[2], a[3]); }
API(kernel32, HeapFree, 3) { gfree(a[2]); return 1; }
API(kernel32, HeapSize, 3) { return gsize(a[2]); }
API(kernel32, HeapValidate, 3) { return 1; }
API(kernel32, HeapCompact, 2) { return 1 << 20; }
API(kernel32, HeapWalk, 2) { set_error(c, 259); return 0; }
API(kernel32, HeapSetInformation, 4) { return 1; }
API(kernel32, GlobalAlloc, 2) { return galloc(a[1]); }
API(kernel32, GlobalReAlloc, 3) { return grealloc(a[0], a[1]); }
API(kernel32, GlobalFree, 1) { gfree(a[0]); return 0; }
API(kernel32, GlobalLock, 1) { return a[0]; }
API(kernel32, GlobalUnlock, 1) { return 1; }
API(kernel32, GlobalSize, 1) { return gsize(a[0]); }
API(kernel32, GlobalHandle, 1) { return a[0]; }
API(kernel32, LocalAlloc, 2) { return galloc(a[1]); }
API(kernel32, LocalFree, 1) { gfree(a[0]); return 0; }
API(kernel32, GlobalMemoryStatus, 1) { u32 p = a[0]; w32(p, 32); w32(p + 4, 30); w32(p + 8, 0x7ff00000); w32(p + 12, 0x5a000000); w32(p + 16, 0x7ff00000); w32(p + 20, 0x5a000000); w32(p + 24, 0x7ffe0000); w32(p + 28, 0x5a000000); return 0; }
API(kernel32, GlobalMemoryStatusEx, 1) { u32 p = a[0]; w32(p + 4, 30); for (int k = 0; k < 6; k++) w64(p + 8 + 8 * k, 0x7ff00000); return 1; }
API(kernel32, IsBadReadPtr, 2) { return a[0] < 0x10000; }
API(kernel32, IsBadWritePtr, 2) { return a[0] < 0x10000; }
API(kernel32, IsBadCodePtr, 1) { return a[0] < 0x10000; }
API(kernel32, IsBadStringPtrA, 2) { return a[0] < 0x10000; }

// ---------------------------------------------------------------- modules and resources
static const char *own[] = {"kernel32", "user32", "gdi32", "advapi32", "ole32", "oleaut32", "shell32", "winmm", "ws2_32", "ntdll", "d3d9", "dsound", "version", "imm32", "shlwapi", "urlmon", NULL};   // written here
API(kernel32, GetModuleHandleA, 1) {
    if (!a[0]) return modules[0].base;
    char n[256]; snprintf(n, sizeof n, "%s", S(a[0]));
    char *b = strrchr(n, '\\'); b = b ? b + 1 : n;
    for (Module *m = modules; m->name; m++) if (m->state && (!strcasecmp(m->name, b) || (!strchr(b, '.') && !strncasecmp(m->name, b, strlen(b)) && m->name[strlen(b)] == '.'))) return m->base;
    for (int k = 0; own[k]; k++) if (!strncasecmp(b, own[k], strlen(own[k]))) return 0x7f000000 + 0x10000 * k;
    set_error(c, 126); return 0;
}
API(kernel32, GetModuleHandleW, 1) { char t[512]; u32 s = a[0] ? gstr(utf8_w(P(a[0]), t, 512)) : 0; u32 r = kernel32_GetModuleHandleA(c, &s); gfree(s); return r; }
// A file of that name next to the game goes first, as in Windows, and asks for the system's by its path: that one is ours.
static u32 system_module(const char *p) {
    const char *b = strrchr(p, '\\'); if (!b || b - p < 9 || strncasecmp(b - 9, "\\system32", 9)) return 0;
    for (int k = 0; own[k]; k++) if (!strncasecmp(b + 1, own[k], strlen(own[k]))) return 0x7f000000 + 0x10000 * k;
    return 0;
}
API(kernel32, LoadLibraryA, 1) {
    u32 sys = system_module(S(a[0])); if (sys) return sys;
    Module *m = module_load(S(a[0]));
    if (m) return m->base;
    u32 h = kernel32_GetModuleHandleA(c, a);
    char p[1100]; const char *base = strrchr(S(a[0]), '\\');
    if (!h && base && !strcasecmp(base + 1, "CvGameCoreDLL.dll") && !access(host_path(S(a[0]), p, sizeof p), R_OK))
        mac_message("This mod has to be built first", "It brings its own program library. Open Mods in the launcher, add the mod there or press Build Now next to it, then start the game with it.", 0);
    if (!h) { logf_("[module] LoadLibrary: no %s", S(a[0])); set_error(c, 126); }
    return h;
}
API(kernel32, LoadLibraryW, 1) { char t[512]; u32 s = gstr(utf8_w(P(a[0]), t, 512)); u32 r = kernel32_LoadLibraryA(c, &s); gfree(s); return r; }
API(kernel32, LoadLibraryExA, 3) { return kernel32_LoadLibraryA(c, a); }
API(kernel32, LoadLibraryExW, 3) { return kernel32_LoadLibraryW(c, a); }
API(kernel32, FreeLibrary, 1) { return 1; }
API(kernel32, GetProcAddress, 2) {
    Module *m = module_at(a[0]); u32 r = 0;
    char o[16]; const char *n = S(a[1]);
    if (a[1] < 0x10000) { snprintf(o, 16, "#%u", a[1]); n = o; }
    if (m) r = module_proc(m, a[1] < 0x10000 ? (char *)(u64)a[1] : n); else if (a[0] - 0x7f000000 < 0x100000) r = api_addr(own[(a[0] - 0x7f000000) >> 16], n);
    if (!r) { logf_("[module] GetProcAddress: no %s", n); set_error(c, 127); }
    return r;
}
static const char *mod_path(u32 h) {
    static __thread char p[600];
    Module *m = h ? module_at(h) : &modules[0];
    if (!m || m == &modules[0]) return win_exe;
    snprintf(p, sizeof p, "%s\\%s", win_dir, m->file);
    for (char *q = p; *q; q++) if (*q == '/') *q = '\\';
    return p;
}
static u32 handle_ex(Ctx *c, u32 flags, u32 what, u32 out, bool wide) {
    u32 r; if (flags & 4) { Module *m = module_at(what); r = m ? m->base : 0; if (!r) set_error(c, 126); } else r = wide ? kernel32_GetModuleHandleW(c, &what) : kernel32_GetModuleHandleA(c, &what);
    w32(out, r); return r != 0;
}
API(kernel32, GetModuleHandleExA, 3) { return handle_ex(c, a[0], a[1], a[2], false); }
API(kernel32, GetModuleHandleExW, 3) { return handle_ex(c, a[0], a[1], a[2], true); }
API(kernel32, GetModuleFileNameA, 3) { return put_a(mod_path(a[0]), S(a[1]), a[2]); }
API(kernel32, GetModuleFileNameW, 3) { return put_w(mod_path(a[0]), P(a[1]), a[2]); }

static u32 res_entry(u32 root, u32 dir, u32 id, bool any) {
    u32 n = r16(dir + 12) + r16(dir + 14);
    for (u32 k = 0; k < n; k++) {
        u32 e = dir + 16 + 8 * k, v = r32(e), hit;
        if (v >> 31) {
            if (id < 0x10000) hit = 0;
            else { u32 s = root + (v & 0x7fffffff); u32 l = r16(s); hit = strlen(S(id)) == l; for (u32 j = 0; hit && j < l; j++) hit = toupper(M[id + j]) == toupper(r16(s + 2 + 2 * j)); }
        } else hit = v == id || (id >= 0x10000 && M[id] == '#' && (u32)atoi(S(id + 1)) == v);
        if (hit || any) return root + (r32(e + 4) & 0x7fffffff);
    }
    return 0;
}
u32 res_find(u32 mod, u32 type, u32 name, u32 *size) {
    Module *m = mod ? module_at(mod) : &modules[0];
    if (!m || !m->rsrc) return 0;
    u32 d = res_entry(m->rsrc, m->rsrc, type, false);
    if (d) d = res_entry(m->rsrc, d, name, false);
    if (d) d = res_entry(m->rsrc, d, 0x409, false) ?: res_entry(m->rsrc, d, 0, true);
    if (d && size) *size = r32(d + 4);
    return d;
}
API(kernel32, FindResourceA, 3) { u32 r = res_find(a[0], a[2], a[1], NULL); if (!r) set_error(c, 1814); return r; }
static u32 narrow(u32 w) { if (w < 0x10000) return w; char t[256]; return gstr(utf8_w(P(w), t, 256)); }
API(kernel32, FindResourceW, 3) { return res_find(a[0], narrow(a[2]), narrow(a[1]), NULL); }
API(kernel32, FindResourceExW, 4) { return res_find(a[0], narrow(a[1]), narrow(a[2]), NULL); }
API(kernel32, LoadResource, 2) { Module *m = module_at(a[1]); return m ? m->base + r32(a[1]) : 0; }
API(kernel32, LockResource, 1) { return a[0]; }
API(kernel32, FreeResource, 1) { return 0; }
API(kernel32, SizeofResource, 2) { return r32(a[1] + 4); }
static const char *errtext(u32 e) { switch (e) { case 0: return "The operation completed successfully.\r\n"; case 2: return "The system cannot find the file specified.\r\n"; case 3: return "The system cannot find the path specified.\r\n"; case 5: return "Access is denied.\r\n"; case 8: return "Not enough memory.\r\n"; } return "Unknown error.\r\n"; }
API(kernel32, FormatMessageA, 7) {                           // flags, source, id, lang, buf, n, args
    const char *s = a[0] & 0x400 ? S(a[1]) : errtext(a[2]); u32 n = (u32)strlen(s);
    if (a[0] & 0x100) { u32 b = galloc(n + 1); strcpy(S(b), s); w32(a[4], b); return n; }
    if (n >= a[5]) { set_error(c, 122); return 0; }
    strcpy(S(a[4]), s); return n;
}
API(kernel32, FormatMessageW, 7) {
    const char *s = errtext(a[2]); u32 n = (u32)strlen(s);
    if (a[0] & 0x100) { u32 b = galloc(2 * n + 2); put_w(s, P(b), n + 1); w32(a[4], b); return n; }
    if (n >= a[5]) { set_error(c, 122); return 0; }
    return put_w(s, P(a[4]), a[5]);
}

// ---------------------------------------------------------------- files
static u32 open_(Ctx *c, const char *p, u32 acc, u32 disp) {
    struct stat st;
    bool there = !stat(p, &st);
    if (there && S_ISDIR(st.st_mode)) { set_error(c, 5); return INVALID; }
    int fl = (acc & 0x40000000 || acc & 0x10000000) ? O_RDWR : O_RDONLY;
    if (disp == 1) fl |= O_CREAT | O_EXCL; else if (disp == 2) fl |= O_CREAT | O_TRUNC; else if (disp == 4) fl |= O_CREAT; else if (disp == 5) fl |= O_TRUNC;
    int fd = open(p, fl | O_CLOEXEC, 0644);
    if (trace || env("CIV_FILES")) logf_("[file] %s %x %u: %s", p, acc, disp, fd < 0 ? strerror(errno) : "ok");
    if (fd < 0) return fail(c, INVALID);
    KObj *o; u32 h = kobj_new(K_FILE, &o);
    o->fd = fd; o->access = acc; o->path = strdup(p);
    set_error(c, there && (disp == 2 || disp == 4) ? 183 : 0);
    return h;
}
API(kernel32, CreateFileA, 7) { if (!strncmp(S(a[0]), "\\\\.\\", 4)) { set_error(c, 2); return INVALID; } return open_(c, HA(a[0]), a[1], a[4]); }
API(kernel32, CreateFileW, 7) { return open_(c, HW(a[0]), a[1], a[4]); }
API(kernel32, OpenFile, 3) { return open_(c, HA(a[0]), 0x80000000, 3); }
API(kernel32, ReadFile, 5) {
    KObj *o = kobj(a[0]);
    if (a[3]) w32(a[3], 0);
    if (!o || o->fd < 0) { set_error(c, 6); return 0; }
    ssize_t n = read(o->fd, P(a[1]) ?: M, a[2]);
    if (n < 0) return fail(c, 0);
    if (a[3]) w32(a[3], (u32)n);
    return 1;
}
API(kernel32, WriteFile, 5) {
    KObj *o = kobj(a[0]);
    if (a[3]) w32(a[3], 0);
    if (o && o->type == K_STD) { fwrite(P(a[1]), 1, a[2], stderr); if (a[3]) w32(a[3], a[2]); return 1; }
    if (!o || o->fd < 0) { set_error(c, 6); return 0; }
    ssize_t n = write(o->fd, P(a[1]), a[2]);
    if (n < 0) return fail(c, 0);
    if (a[3]) w32(a[3], (u32)n);
    return 1;
}
API(kernel32, SetFilePointer, 4) {
    KObj *o = kobj(a[0]);
    if (!o || o->fd < 0) { set_error(c, 6); return INVALID; }
    off_t d = a[2] ? (i64)((u64)r32(a[2]) << 32 | a[1]) : (i32)a[1];
    off_t r = lseek(o->fd, d, a[3] == 0 ? SEEK_SET : a[3] == 1 ? SEEK_CUR : SEEK_END);
    if (r < 0) { set_error(c, 131); return INVALID; }
    if (a[2]) w32(a[2], (u32)(r >> 32));
    set_error(c, 0); return (u32)r;
}
API(kernel32, SetFilePointerEx, 5) {
    KObj *o = kobj(a[0]); if (!o || o->fd < 0) { set_error(c, 6); return 0; }
    off_t r = lseek(o->fd, (i64)((u64)a[2] << 32 | a[1]), a[4] == 0 ? SEEK_SET : a[4] == 1 ? SEEK_CUR : SEEK_END); if (r < 0) { set_error(c, 131); return 0; }
    if (a[3]) w64(a[3], r); return 1;
}
API(kernel32, SetEndOfFile, 1) { KObj *o = kobj(a[0]); return o && !ftruncate(o->fd, lseek(o->fd, 0, SEEK_CUR)); }
API(kernel32, FlushFileBuffers, 1) { return 1; }
API(kernel32, GetFileSize, 2) { KObj *o = kobj(a[0]); struct stat st; if (!o || fstat(o->fd, &st)) { set_error(c, 6); return INVALID; } if (a[1]) w32(a[1], (u32)(st.st_size >> 32)); set_error(c, 0); return (u32)st.st_size; }
API(kernel32, GetFileSizeEx, 2) { KObj *o = kobj(a[0]); struct stat st; if (!o || fstat(o->fd, &st)) return 0; w64(a[1], st.st_size); return 1; }
API(kernel32, GetFileType, 1) { KObj *o = kobj(a[0]); return !o ? 0 : o->type == K_STD ? 2 : 1; }
API(kernel32, LockFile, 5) { return 1; }
API(kernel32, UnlockFile, 5) { return 1; }
API(kernel32, SetFileTime, 4) { KObj *o = kobj(a[0]); if (o && a[3]) { u64 f = r64(a[3]) - EPOCH; struct timeval t[2] = {{f / 10000000, 0}, {f / 10000000, 0}}; futimes(o->fd, t); } return 1; }
static u32 attrs(const struct stat *s) { return S_ISDIR(s->st_mode) ? 0x10 : s->st_mode & 0200 ? 0x20 : 0x21; }
API(kernel32, GetFileInformationByHandle, 2) {
    KObj *o = kobj(a[0]); struct stat s; if (!o || fstat(o->fd, &s)) return 0;
    u32 p = a[1]; w32(p, attrs(&s)); w64(p + 4, unix_ft(s.st_birthtimespec)); w64(p + 12, unix_ft(s.st_atimespec)); w64(p + 20, unix_ft(s.st_mtimespec));
    w32(p + 28, 0x1234); w32(p + 32, (u32)(s.st_size >> 32)); w32(p + 36, (u32)s.st_size); w32(p + 40, s.st_nlink); w32(p + 44, 0); w32(p + 48, (u32)s.st_ino); return 1;
}
static u32 getattr_(Ctx *c, const char *p) { struct stat s; if (stat(p, &s)) return fail(c, INVALID); return attrs(&s); }
API(kernel32, GetFileAttributesA, 1) { return getattr_(c, HA(a[0])); }
API(kernel32, GetFileAttributesW, 1) { return getattr_(c, HW(a[0])); }
static u32 attrex(Ctx *c, const char *f, u32 p) { struct stat s; if (stat(f, &s)) return fail(c, 0); w32(p, attrs(&s)); w64(p + 4, unix_ft(s.st_birthtimespec)); w64(p + 12, unix_ft(s.st_atimespec)); w64(p + 20, unix_ft(s.st_mtimespec)); w32(p + 28, (u32)(s.st_size >> 32)); w32(p + 32, (u32)s.st_size); return 1; }
API(kernel32, GetFileAttributesExA, 3) { return attrex(c, HA(a[0]), a[2]); }
API(kernel32, GetFileAttributesExW, 3) { return attrex(c, HW(a[0]), a[2]); }
static u32 setattr_(Ctx *c, const char *p, u32 v) { struct stat s; if (stat(p, &s)) return fail(c, 0); if (!S_ISDIR(s.st_mode)) chmod(p, v & 1 ? s.st_mode & ~0222 : s.st_mode | 0200); return 1; }
API(kernel32, SetFileAttributesA, 2) { return setattr_(c, HA(a[0]), a[1]); }
API(kernel32, SetFileAttributesW, 2) { return setattr_(c, HW(a[0]), a[1]); }
static u32 ok(Ctx *c, int r) { return r ? fail(c, 0) : 1; }
API(kernel32, DeleteFileA, 1) { return ok(c, unlink(HA(a[0]))); }
API(kernel32, DeleteFileW, 1) { return ok(c, unlink(HW(a[0]))); }
static u32 move_(Ctx *c, const char *x, const char *y, bool replace) { struct stat s; if (!replace && !stat(y, &s) && strcasecmp(x, y)) { set_error(c, 183); return 0; } return ok(c, rename(x, y)); }
API(kernel32, MoveFileA, 2) { return move_(c, HA(a[0]), HA(a[1]), false); }
API(kernel32, MoveFileW, 2) { return move_(c, HW(a[0]), HW(a[1]), false); }
API(kernel32, MoveFileExW, 3) { return move_(c, HW(a[0]), HW(a[1]), a[2] & 1); }
API(kernel32, MoveFileExA, 3) { return move_(c, HA(a[0]), HA(a[1]), a[2] & 1); }
static u32 copy_(Ctx *c, const char *x, const char *y, bool keep) {
    struct stat s; if (keep && !stat(y, &s)) { set_error(c, 80); return 0; }
    int i = open(x, O_RDONLY); if (i < 0) return fail(c, 0);
    int o = open(y, O_WRONLY | O_CREAT | O_TRUNC, 0644); if (o < 0) { fail(c, 0); close(i); return 0; }
    char b[65536]; ssize_t n; while ((n = read(i, b, sizeof b)) > 0) write(o, b, n);
    close(i); close(o); return 1;
}
API(kernel32, CopyFileA, 3) { return copy_(c, HA(a[0]), HA(a[1]), a[2]); }
API(kernel32, CreateDirectoryA, 2) { return ok(c, mkdir(HA(a[0]), 0755)); }
API(kernel32, CreateDirectoryW, 2) { return ok(c, mkdir(HW(a[0]), 0755)); }
API(kernel32, RemoveDirectoryA, 1) { return ok(c, rmdir(HA(a[0]))); }
API(kernel32, RemoveDirectoryW, 1) { return ok(c, rmdir(HW(a[0]))); }
static u32 setcwd(Ctx *c, const char *w) { char h[1200], f[512]; struct stat s; host_path(w, h, sizeof h); if (stat(h, &s) || !S_ISDIR(s.st_mode)) { set_error(c, 3); return 0; } full_win(w, f, sizeof f); strcpy(cwd, f); return 1; }
API(kernel32, SetCurrentDirectoryA, 1) { char t[1024]; return setcwd(c, utf8_a(S(a[0]), t, sizeof t)); }
API(kernel32, SetCurrentDirectoryW, 1) { char t[1024]; return setcwd(c, utf8_w(P(a[0]), t, sizeof t)); }
static u32 outA(const char *s, u32 p, u32 n) { u32 l = put_a(s, NULL, 0); if (l + 1 > n) return l + 1; put_a(s, S(p), n); return l; }
static u32 outW(const char *s, u32 p, u32 n) { u32 l = put_w(s, NULL, 0); if (l + 1 > n) return l + 1; put_w(s, P(p), n); return l; }
API(kernel32, GetCurrentDirectoryA, 2) { return outA(cwd, a[1], a[0]); }
API(kernel32, GetCurrentDirectoryW, 2) { return outW(cwd, a[1], a[0]); }
API(kernel32, GetWindowsDirectoryA, 2) { return outA("C:\\Windows", a[0], a[1]); }
API(kernel32, GetWindowsDirectoryW, 2) { return outW("C:\\Windows", a[0], a[1]); }
API(kernel32, GetSystemDirectoryA, 2) { return outA("C:\\Windows\\System32", a[0], a[1]); }
API(kernel32, GetSystemDirectoryW, 2) { return outW("C:\\Windows\\System32", a[0], a[1]); }
API(kernel32, GetTempPathA, 2) { return outA("C:\\Users\\Player\\Temp\\", a[1], a[0]); }
API(kernel32, GetTempPathW, 2) { return outW("C:\\Users\\Player\\Temp\\", a[1], a[0]); }
API(kernel32, GetFullPathNameA, 4) { char t[1024], f[1100]; full_win(utf8_a(S(a[0]), t, sizeof t), f, sizeof f); size_t l = strlen(S(a[0])); if (l && (S(a[0])[l - 1] == '\\' || S(a[0])[l - 1] == '/') && f[strlen(f) - 1] != '\\') strcat(f, "\\"); u32 n = outA(f, a[2], a[1]); if (a[3]) { char *s = n < a[1] ? strrchr(S(a[2]), '\\') : NULL; w32(a[3], s && s[1] ? G(s + 1) : 0); } return n; }
API(kernel32, GetFullPathNameW, 4) { char t[1024], f[1100]; full_win(utf8_w(P(a[0]), t, sizeof t), f, sizeof f); u32 n = outW(f, a[2], a[1]); if (a[3]) { u32 s = 0; if (n < a[1]) for (u32 k = 0; k < n; k++) if (r16(a[2] + 2 * k) == '\\') s = a[2] + 2 * k + 2; w32(a[3], s); } return n; }
API(kernel32, GetShortPathNameA, 3) { u32 n = (u32)strlen(S(a[0])); if (n < a[2]) memmove(P(a[1]), P(a[0]), n + 1); return n; }
API(kernel32, GetLongPathNameA, 3) { return kernel32_GetShortPathNameA(c, a); }
static u32 temp_(Ctx *c, const char *dir, const char *pre, u32 uniq, char *o, size_t n) {
    for (u32 k = uniq ? uniq : ticks() & 0xffff; ; k++) {
        char h[1200]; snprintf(o, n, "%s%s%.3s%X.tmp", dir, dir[strlen(dir) - 1] == '\\' ? "" : "\\", pre, k & 0xffff);
        if (uniq) return k;
        int fd = open(host_path(o, h, sizeof h), O_CREAT | O_EXCL | O_RDWR, 0644);
        if (fd >= 0) { close(fd); return k & 0xffff; }
        if (errno != EEXIST) return fail(c, 0);
    }
}
API(kernel32, GetTempFileNameA, 4) { char o[600]; u32 r = temp_(c, S(a[0]), S(a[1]), a[2], o, sizeof o); if (r) put_a(o, S(a[3]), 260); return r; }
API(kernel32, GetTempFileNameW, 4) { char d[512], p[32], o[600]; u32 r = temp_(c, utf8_w(P(a[0]), d, 512), utf8_w(P(a[1]), p, 32), a[2], o, sizeof o); if (r) put_w(o, P(a[3]), 260); return r; }
API(kernel32, GetLogicalDrives, 0) { return 4; }
API(kernel32, GetDriveTypeA, 1) { return !a[0] || toupper(M[a[0]]) == 'C' || M[a[0]] == '\\' ? 3 : 1; }
API(kernel32, GetDriveTypeW, 1) { return !a[0] || toupper(r16(a[0])) == 'C' ? 3 : 1; }
API(kernel32, GetDiskFreeSpaceA, 5) { w32(a[1], 8); w32(a[2], 512); w32(a[3], 4000000); w32(a[4], 8000000); return 1; }
API(kernel32, GetDiskFreeSpaceExA, 4) { for (int k = 1; k < 4; k++) if (a[k]) w64(a[k], 20ull << 30); return 1; }
API(kernel32, GetVolumeInformationA, 8) { if (a[1]) strcpy(S(a[1]), "Game"); if (a[3]) w32(a[3], 0x12345678); if (a[4]) w32(a[4], 255); if (a[5]) w32(a[5], 6); if (a[6]) strcpy(S(a[6]), "NTFS"); return 1; }

// ---- searching
static bool match(const char *p, const char *s) {
    for (; *p; p++, s++) {
        if (*p == '*') { while (*p == '*') p++; if (!*p) return true; for (; *s; s++) if (match(p, s)) return true; return !strcmp(p, ".") || !strcmp(p, ".*"); }
        if (!*s) return !strcmp(p, ".*");
        if (*p != '?' && tolower((u8)*p) != tolower((u8)*s)) return false;
        if (*p == '?' && ((u8)*s & 0xc0) == 0xc0) while (((u8)s[1] & 0xc0) == 0x80) s++;
    }
    return !*s;
}
static int byname(const void *x, const void *y) { return strcasecmp(*(char **)x, *(char **)y); }
static bool find_fill(KObj *o, u32 p, bool wide) {
    for (; o->pos < o->n; o->pos++) {
        char f[1500]; struct stat s; const char *n = o->names[o->pos];
        snprintf(f, sizeof f, "%s/%s", o->dir, n);
        if (stat(f, &s)) continue;
        o->pos++;
        memset(P(p), 0, wide ? 592 : 320);
        w32(p, attrs(&s)); w64(p + 4, unix_ft(s.st_birthtimespec)); w64(p + 12, unix_ft(s.st_atimespec)); w64(p + 20, unix_ft(s.st_mtimespec));
        w32(p + 28, (u32)(s.st_size >> 32)); w32(p + 32, (u32)s.st_size);
        if (wide) put_w(n, P(p + 44), 260); else put_a(n, S(p + 44), 260);
        return true;
    }
    return false;
}
static u32 find_(Ctx *c, const char *win, u32 p, bool wide) {
    char w[1100]; full_win(win, w, sizeof w);
    size_t l = strlen(win);
    char *b = strrchr(w, '\\'); char pat[512], dir[1200];
    snprintf(pat, sizeof pat, "%s", b + 1); *b = 0;
    if (l && (win[l - 1] == '\\' || win[l - 1] == '/')) { set_error(c, 2); return INVALID; }
    host_path(strlen(w) < 3 ? "C:\\" : w, dir, sizeof dir);
    DIR *d = opendir(dir);
    if (!d) { set_error(c, 3); return INVALID; }
    KObj *o; u32 h = kobj_new(K_FIND, &o); int cap = 0;
    o->dir = strdup(dir);
    for (struct dirent *e; (e = readdir(d));) {
        if (!strcmp(e->d_name, ".DS_Store") || !strncmp(e->d_name, "._", 2) || !match(pat, e->d_name)) continue;
        if (o->n == cap) o->names = realloc(o->names, (cap = cap * 2 + 16) * sizeof(char *));
        o->names[o->n++] = strdup(e->d_name);
    }
    closedir(d);
    qsort(o->names, o->n, sizeof(char *), byname);
    if (!find_fill(o, p, wide)) { kernel32_CloseHandle(c, &h); set_error(c, 2); return INVALID; }
    set_error(c, 0); return h;
}
API(kernel32, FindFirstFileA, 2) { char t[1024]; return find_(c, utf8_a(S(a[0]), t, sizeof t), a[1], false); }
API(kernel32, FindFirstFileW, 2) { char t[1024]; return find_(c, utf8_w(P(a[0]), t, sizeof t), a[1], true); }
API(kernel32, FindFirstFileExW, 6) { char t[1024]; return find_(c, utf8_w(P(a[0]), t, sizeof t), a[2], true); }
API(kernel32, FindNextFileA, 2) { KObj *o = kobj(a[0]); if (o && find_fill(o, a[1], false)) return 1; set_error(c, 18); return 0; }
API(kernel32, FindNextFileW, 2) { KObj *o = kobj(a[0]); if (o && find_fill(o, a[1], true)) return 1; set_error(c, 18); return 0; }
API(kernel32, FindClose, 1) { return kernel32_CloseHandle(c, a); }
API(kernel32, FindFirstChangeNotificationA, 3) { return kobj_new(K_NEVER, NULL); }
API(kernel32, FindNextChangeNotification, 1) { return 1; }
API(kernel32, FindCloseChangeNotification, 1) { return kernel32_CloseHandle(c, a); }

// ---- files in memory: read whole; written back when the view goes
static struct { u32 at, size; int fd; off_t off; } views[256];
API(kernel32, CreateFileMappingA, 6) {
    KObj *f = a[0] == INVALID ? NULL : kobj(a[0]), *o; struct stat s = {0};
    if (a[0] != INVALID && (!f || fstat(f->fd, &s))) { set_error(c, 6); return 0; }
    if (f && !s.st_size && !a[4]) { set_error(c, 1006); return 0; }
    u32 h = kobj_new(K_MAP, &o);
    o->size = a[4] ? a[4] : (u32)s.st_size; o->prot = a[2];
    if (f) { o->fd = dup(f->fd); if (a[4] > s.st_size && a[2] & 4) ftruncate(o->fd, a[4]); }
    set_error(c, 0); return h;
}
API(kernel32, MapViewOfFile, 5) {
    KObj *o = kobj(a[0]); if (!o) { set_error(c, 6); return 0; }
    off_t off = (off_t)a[2] << 32 | a[3];
    u32 n = a[4] ? a[4] : o->size - (u32)off, at = vm_alloc(0, n);
    if (!at) { set_error(c, 8); return 0; }
    if (o->fd >= 0) for (u32 k = 0; k < n;) { ssize_t r = pread(o->fd, M + at + k, n - k, off + k); if (r <= 0) break; k += r; }
    if (a[1] & 2 && o->fd >= 0) for (int k = 0; k < 256; k++) if (!views[k].at) { views[k].at = at; views[k].size = n; views[k].fd = dup(o->fd); views[k].off = off; break; }
    return at;
}
API(kernel32, FlushViewOfFile, 2) { for (int k = 0; k < 256; k++) if (views[k].at == a[0]) pwrite(views[k].fd, M + a[0], views[k].size, views[k].off); return 1; }
API(kernel32, UnmapViewOfFile, 1) { kernel32_FlushViewOfFile(c, a); for (int k = 0; k < 256; k++) if (views[k].at == a[0]) { close(views[k].fd); views[k].at = 0; } vm_free(a[0]); return 1; }

// ---- the console
static u32 stdh[3];
API(kernel32, GetStdHandle, 1) { u32 k = -10 - a[0]; if (k > 2) return INVALID; if (!stdh[k]) stdh[k] = kobj_new(K_STD, NULL); return stdh[k]; }
API(kernel32, SetStdHandle, 2) { return 1; }
API(kernel32, SetHandleCount, 1) { return a[0]; }
API(kernel32, GetConsoleMode, 2) { return 0; }
API(kernel32, SetConsoleMode, 2) { return 0; }
API(kernel32, ReadConsoleA, 5) { return 0; }
API(kernel32, ReadConsoleW, 5) { return 0; }
API(kernel32, WriteConsoleA, 5) { return 0; }
API(kernel32, WriteConsoleW, 5) { return 0; }
API(kernel32, ReadConsoleInputA, 4) { return 0; }
API(kernel32, ReadConsoleInputW, 4) { return 0; }
API(kernel32, PeekConsoleInputA, 4) { return 0; }
API(kernel32, GetNumberOfConsoleInputEvents, 2) { return 0; }
API(kernel32, PeekNamedPipe, 6) { return 0; }
API(kernel32, CreatePipe, 4) { return 0; }
API(kernel32, DeviceIoControl, 8) { return 0; }
API(kernel32, GetProfileStringA, 5) { if (a[4]) { snprintf(S(a[3]), a[4], "%s", a[2] ? S(a[2]) : ""); return (u32)strlen(S(a[3])); } return 0; }
API(kernel32, MulDiv, 3) { if (!a[2]) return INVALID; i64 p = (i64)(i32)a[0] * (i32)a[1], d = (i32)a[2]; return (u32)(((p < 0) == (d < 0) ? p + d / 2 : p - d / 2) / d); }

// ---- .ini files
static u32 ini_get(const char *sec, const char *key, const char *def, char *out, u32 n, const char *path) {
    FILE *f = fopen(path, "r"); char l[2048]; bool in = false; const char *v = def ? def : ""; char *s = NULL;
    while (f && fgets(l, sizeof l, f)) {
        char *p = l; while (isspace((u8)*p)) p++;
        char *e = p + strlen(p); while (e > p && isspace((u8)e[-1])) *--e = 0;
        if (*p == '[') { char *q = strchr(p, ']'); if (q) *q = 0; in = !strcasecmp(p + 1, sec); continue; }
        char *q = strchr(p, '=');
        if (!in || !q || *p == ';') continue;
        *q = 0; for (char *t = q; t > p && isspace((u8)t[-1]);) *--t = 0;
        if (strcasecmp(p, key)) continue;
        for (q++; isspace((u8)*q); q++) ;
        s = strdup(q); v = s; break;
    }
    if (f) fclose(f);
    if (n) snprintf(out, n, "%s", v);
    free(s);
    return n ? (u32)strlen(out) : 0;
}
API(kernel32, GetPrivateProfileStringA, 6) { if (!a[0] || !a[1]) { if (a[4]) M[a[3]] = 0; return 0; } return ini_get(S(a[0]), S(a[1]), S(a[2]), S(a[3]), a[4], HA(a[5])); }
// The names of all sections (no sec), or a section's lines: each ends with 0, and the last with another.
static u32 ini_list(const char *sec, u32 out, u32 n, const char *path) {
    FILE *f = fopen(path, "r"); char l[2048]; bool in = false; u32 k = 0; if (!n) return 0;
    while (f && fgets(l, sizeof l, f)) {
        char *p = l; while (isspace((u8)*p)) p++;
        char *e = p + strlen(p); while (e > p && isspace((u8)e[-1])) *--e = 0;
        if (*p == '[') { char *q = strchr(p, ']'); if (q) *q = 0; p++; in = sec && !strcasecmp(p, sec); if (sec) continue; }
        else if (!in || !*p || *p == ';') continue;
        else { char *q = strchr(p, '='); if (q) { char *t = q; while (t > p && isspace((u8)t[-1])) t--; char *v = q + 1; while (isspace((u8)*v)) v++; *t++ = '='; memmove(t, v, strlen(v) + 1); } }
        u32 m = (u32)strlen(p); if (k + m + 2 > n) { k = n - 2; break; }
        put_w(p, P(out + 2 * k), n - k); k += m + 1;
    }
    if (f) fclose(f);
    w16(out + 2 * k, 0); if (!k && n > 1) w16(out + 2, 0); return k;
}
API(kernel32, GetPrivateProfileSectionNamesW, 3) { return ini_list(NULL, a[0], a[1], HW(a[2])); }
API(kernel32, GetPrivateProfileSectionW, 4) { char s[256]; return ini_list(utf8_w(P(a[0]), s, sizeof s), a[1], a[2], HW(a[3])); }
API(kernel32, GetPrivateProfileStringW, 6) {
    char s[256], k[256], d[1024], o[2048]; if (!a[0] || !a[1]) { if (a[4]) w16(a[3], 0); return 0; }
    utf8_w(P(a[0]), s, sizeof s); utf8_w(P(a[1]), k, sizeof k); *d = 0; if (a[2]) utf8_w(P(a[2]), d, sizeof d);
    ini_get(s, k, d, o, sizeof o, HW(a[5])); size_t l = strlen(o); if (l > 1 && (*o == '"' || *o == '\'') && o[l - 1] == *o) { o[l - 1] = 0; memmove(o, o + 1, l - 1); }
    return a[4] ? put_w(o, P(a[3]), a[4]) : 0;
}
API(kernel32, GetPrivateProfileIntA, 4) { char t[64], d[16]; snprintf(d, 16, "%d", a[2]); ini_get(S(a[0]), S(a[1]), d, t, 64, HA(a[3])); return atoi(t); }
// A new value goes in place of the old one, or at the end of its section. No key: the whole section goes; no value: the key does.
API(kernel32, WritePrivateProfileStringA, 4) {
    if (!a[0]) return 0;                                  // only empties Windows' cache
    const char *sec = S(a[0]), *key = S(a[1]), *val = S(a[2]); size_t ns = strlen(sec), nk = key ? strlen(key) : 0, n = 0; char *text = NULL;
    char path[2048], tmp[2060]; snprintf(path, sizeof path, "%s", HA(a[3])); if (!*path) { set_error(c, 3); return 0; } snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(path, "rb"); if (f) { fseek(f, 0, SEEK_END); n = ftell(f); rewind(f); } else if (errno != ENOENT) { set_error(c, 5); return 0; }
    text = malloc(n + 1); if (f) { n = fread(text, 1, n, f); fclose(f); } text[n] = 0;
    if (!(f = fopen(tmp, "wb"))) { free(text); set_error(c, 5); return 0; }
    bool in = false, done = !key || !val;       // hold: empty lines, which a new value goes in front of
    char *hold = malloc(n + 1); size_t held = 0;
    for (char *l = text; *l;) {
        size_t k = strcspn(l, "\n"); if (l[k]) k++;
        char *s = l + strspn(l, " \t"); bool drop = false;
        if (*s == '[') {
            if (in && !done) { fprintf(f, "%s=%s\r\n", key, val); done = true; }
            char *e = memchr(s, ']', l + k - s); in = e && (size_t)(e - s - 1) == ns && !strncasecmp(s + 1, sec, ns);
            drop = in && !key;
        } else if (in && !key) drop = true;
        else if (in && !strncasecmp(s, key, nk) && s[nk + strspn(s + nk, " \t")] == '=') { drop = true; if (!done) { fwrite(hold, 1, held, f); held = 0; fprintf(f, "%s=%s\r\n", key, val); done = true; } }
        if (!drop && (*s == '\r' || *s == '\n')) { memcpy(hold + held, l, k); held += k; }
        else if (!drop) { fwrite(hold, 1, held, f); held = 0; fwrite(l, 1, k, f); if (l[k - 1] != '\n') fputs("\r\n", f); }
        l += k;
    }
    if (!done) { if (!in) { fwrite(hold, 1, held, f); held = 0; fprintf(f, "[%s]\r\n", sec); } fprintf(f, "%s=%s\r\n", key, val); }
    fwrite(hold, 1, held, f); free(hold); free(text);
    bool bad = ferror(f); if (fclose(f) || bad || rename(tmp, path)) { unlink(tmp); set_error(c, 5); return 0; }
    return 1;
}
