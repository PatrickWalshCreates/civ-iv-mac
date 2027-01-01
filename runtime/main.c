// SPDX-License-Identifier: GPL-3.0-or-later
// usage: <game> <folder with the game> <folder for saves and settings> [arguments for the game]
// Inside the app that the launcher builds: <game> [arguments for the game]
#include "win.h"
#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <signal.h>
#include <mach-o/dyld.h>
#include <sys/stat.h>
#include <unistd.h>

char guest_args[1024];
int mac_main(void);
extern Module *start_order[];
extern int nstart;
extern const char game_folder[];                          // in Files; from build_game.py

// ---------------------------------------------------------------- the program's other lives: a mod's restart, the launcher after a crash
static char self[1024], again[1024]; static bool restart, bundled;
void restart_with(const char *args) { snprintf(again, sizeof again, "%s", args); restart = true; }
static void become(char *const v[]) {
    sigset_t none; sigemptyset(&none); sigprocmask(SIG_SETMASK, &none, NULL); pthread_sigmask(SIG_SETMASK, &none, NULL);
    for (int f = 3; f < 256; f++) fcntl(f, F_SETFD, FD_CLOEXEC);
    execv(v[0], v);
}
void restart_now(void) {
    if (!restart) return;
    char *in[] = {self, again, NULL}, *out[] = {self, game_dir, data_dir, again, NULL};
    become(bundled ? in : out);
}
static void crashed(void) {                              // the launcher explains; while it still waits for the game, it knows by itself
    const char *l = env("CIV_LAUNCHER"), *g = env("CIV_GAME");
    if (l && g && getppid() == 1) { char *v[] = {(char *)l, "--crashed", (char *)g, NULL}; become(v); }
}

extern int fptrap;
static void on_signal(int s, siginfo_t *i, void *u) {
    ucontext_t *x = u;
    if (fptrap && (x->uc_mcontext->__ns.__fpcr & 0x700) && (s == SIGFPE || s == SIGILL)) {       // tests: an invalid operation; go on until the next call
        x->uc_mcontext->__ns.__fpcr &= ~0x700u; static int n; u64 pc = x->uc_mcontext->__ss.__pc; Dl_info d;
        if (x->uc_mcontext->__ss.__x[28] == (u64)M && n++ < 150) { fprintf(stderr, "[nan] %s, %s, d16 %g d17 %g d18 %g d0 %g\n", host_where((void *)pc), dladdr((void *)pc, &d) ? d.dli_sname : "", ((double *)&x->uc_mcontext->__ns.__v[16])[0], ((double *)&x->uc_mcontext->__ns.__v[17])[0], ((double *)&x->uc_mcontext->__ns.__v[18])[0], ((double *)&x->uc_mcontext->__ns.__v[0])[0]); }
        return;
    }
    fprintf(stderr, "[fatal] signal %d at %p, code %p\n", s, i->si_addr, (void *)x->uc_mcontext->__ss.__pc);
    if ((u8 *)i->si_addr >= M && (u8 *)i->si_addr < M + (1ull << 32)) fprintf(stderr, "[fatal] game address %08x\n", (u32)((u8 *)i->si_addr - M));
    if (cur) {
        u64 *r = x->uc_mcontext->__ss.__x; u64 pc = x->uc_mcontext->__ss.__pc;
        const char *w = host_where((void *)pc); fprintf(stderr, "[fatal] in %s\n", w);
        if (r[28] == (u64)M) for (int k = 0; k < 8; k++) cur->r[k] = (u32)r[19 + k];           // stopped in the program itself
        backtrace_guest(cur);
    }
    void *b[40]; int n = backtrace(b, 40); backtrace_symbols_fd(b, n, 2);
    crashed(); _exit(70 + s);
}
void drive_start(void);
void guest_run_main(void) {
    drive_start();
    guest_lock();
    Module *m = module_load(modules[0].name);
    if (!m) fatal("the game is not in %s", game_dir);
    extern bool d3d_sm3; d3d_sm3 = module_load("d3d9.dll") != NULL;                            // an add-on next to the game: before the first thread, as it has data for each
    cur = ctx_new(r32(m->base + r32(m->base + 0x3c) + 24 + 72));
    modules_start();
    u32 r = guest_call(m->entry, 0);
    logf_("[exit] the program returned %d", r);
    mac_quit(r);
}
// The app lies in <support>/Games and the unpacked installer in <support>/Files; saves and settings go to <support>/Saves/<app's name>.
static void from_bundle(void) {
    char app[1024]; snprintf(app, sizeof app, "%s", self);
    for (int k = 0; k < 3; k++) { char *s = strrchr(app, '/'); if (s) *s = 0; }
    char name[256], support[1024], path[1100]; snprintf(name, sizeof name, "%s", strrchr(app, '/') + 1); if (strstr(name, ".app")) *strstr(name, ".app") = 0;
    snprintf(support, sizeof support, "%s", app); for (int k = 0; k < 2; k++) { char *s = strrchr(support, '/'); if (s) *s = 0; }
    snprintf(path, sizeof path, "%s/Files/%s", support, game_folder);
    if (access(path, R_OK)) { snprintf(support, sizeof support, "%s/Library/Application Support/Civ IV for Mac", getenv("HOME") ?: ""); snprintf(path, sizeof path, "%s/Files/%s", support, game_folder); }   // the app was moved
    snprintf(game_dir, sizeof game_dir, "%s", path);
    snprintf(path, sizeof path, "%s/Saves", support); mkdir(path, 0755);
    snprintf(data_dir, sizeof data_dir, "%s/%s", path, name); mkdir(data_dir, 0755);
    char log[1100]; snprintf(log, sizeof log, "%s/game.log", data_dir); int f = open(log, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (f >= 0) { dup2(f, 2); close(f); }
}
// The games' own settings file can hold a size that stands above the list in their options. CIV_SIZE=WxH, "display" or "game".
int size_w, size_h;
static void screen_ini(void) {
    const char *want = env("CIV_SIZE"); int w = 0, h = 0; bool game = want && !strcmp(want, "game");
    if (!game && (!want || sscanf(want, "%dx%d", &w, &h) != 2)) mac_screen(&w, &h);
    size_w = w; size_h = h;
    char dir[512], d[600], p[1400]; snprintf(dir, sizeof dir, "%s", win_exe); *strrchr(dir, '\\') = 0;
    snprintf(d, sizeof d, "C:\\Users\\Player\\Documents\\My Games%s", strrchr(dir, '\\')); host_path(d, p, sizeof p); mkdir(p, 0755);
    snprintf(p + strlen(p), sizeof p - strlen(p), "/CivilizationIV.ini");
    FILE *f = fopen(p, "r"); static char text[1 << 17]; size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0; if (f) fclose(f); text[n] = 0;
    if (n >= sizeof text - 1) return;
    if (!n) {                                            // before the first start: the games add everything else
        if ((f = fopen(p, "w"))) { fprintf(f, "[DEBUG]\r\n\r\nScreenHeight = %d\r\nScreenWidth = %d\r\n", h, w); fclose(f); } return;
    }
    char tmp[1420]; snprintf(tmp, sizeof tmp, "%s.new", p); if (!(f = fopen(tmp, "w"))) return;
    for (char *l = text; *l;) {
        size_t k = strcspn(l, "\n"); if (l[k]) k++;
        const char *end = k > 1 && l[k - 2] == '\r' ? "\r\n" : "\n";
        if (!strncmp(l, "ScreenHeight", 12)) fprintf(f, "ScreenHeight = %d%s", h, end); else if (!strncmp(l, "ScreenWidth", 11)) fprintf(f, "ScreenWidth = %d%s", w, end); else fwrite(l, 1, k, f);
        l += k;
    }
    if (ferror(f) | fclose(f)) unlink(tmp); else rename(tmp, p);
}
int main(int argc, char **argv) {
    u32 n = sizeof self; char t[1024]; if (_NSGetExecutablePath(t, &n) || !realpath(t, self)) snprintf(self, sizeof self, "%s", argv[0]);
    bundled = strstr(self, ".app/Contents/MacOS/"); int k = 1;
    if (bundled) from_bundle();
    else {
        if (argc < 3) { fprintf(stderr, "usage: %s <game folder> <data folder> [arguments]\n", argv[0]); return 2; }
        snprintf(game_dir, sizeof game_dir, "%s", argv[1]); snprintf(data_dir, sizeof data_dir, "%s", argv[2]); k = 3;
    }
    for (; k < argc; k++) { size_t n = strlen(guest_args); snprintf(guest_args + n, sizeof guest_args - n, "%s%s", n ? " " : "", argv[k]); }
    if (!strcmp(game_folder, "Civ4Colonization")) snprintf(win_dir, sizeof win_dir, "C:\\Sid Meier's Civilization IV Colonization");
    static const char *dirs[] = {"", "/Documents", "/Documents/My Games", "/Temp", "/AppData", "/LocalAppData", "/ProgramData", "/Drive"};
    for (k = 0; k < 8; k++) { char p[1200]; snprintf(p, sizeof p, "%s%s", data_dir, dirs[k]); mkdir(p, 0755); }
    static u8 alt[1 << 16]; stack_t ss = {.ss_sp = alt, .ss_size = sizeof alt}; sigaltstack(&ss, NULL);
    struct sigaction s = {.sa_sigaction = on_signal, .sa_flags = SA_SIGINFO | SA_ONSTACK};
    int sig[] = {SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE, SIGABRT};
    for (k = 0; k < 6; k++) sigaction(sig[k], &s, NULL);
    signal(SIGPIPE, SIG_IGN);
    guest_init();
    snprintf(win_exe, sizeof win_exe, "%s\\%s", win_dir, modules[0].file);
    for (char *p = win_exe; *p; p++) if (*p == '/') *p = '\\';
    char d[512]; snprintf(d, sizeof d, "%s", win_exe); *strrchr(d, '\\') = 0;
    path_init(d);
    if (bundled || env("CIV_SIZE")) screen_ini();
    return mac_main();
}
