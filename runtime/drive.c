// SPDX-License-Identifier: GPL-3.0-or-later
// Tests: with CIV_DRIVE=<file> the game takes its input from the lines added to that file, not from the Mac.
//   move x y | click x y | dbl x y | rclick x y | drag x y x y | key vk | down vk | up vk | type text | wait ms | shot file.png
#include "win.h"
#include <ctype.h>
#include <unistd.h>
char drive_shot[1024]; volatile int drive_want;
i32 code_at(u32 a); void *code_set(u32 a, void *h);
extern char rt_spy[]; static struct { u32 at; void *host; } spies[400]; static int nspy;
void *drive_spy(u32 a, const u32 *r, const u32 *sp) {       // only calls through a pointer come by here
    int k = 0; while (spies[k].at != a) k++;
    fprintf(stderr, "[spy] %08x eax %x ecx %x edx %x ebx %x esi %x edi %x, args %x %x %x %x, from %s", a, r[0], r[1], r[2], r[3], r[4], r[5], sp[1], sp[2], sp[3], sp[4], where(sp[0]));
    for (int k = 1; k < 8; k++) if (r[k] >= 0x20000000 && r[k] < 0xf0000000) fprintf(stderr, " [r%d]=%x", k, r32(r[k]));
    for (int j = 1, n = 0; j < 200 && n < 10; j++) if (sp[j] > 0x401000 && sp[j] < 0xb00000 && M[sp[j] - 5] == 0xe8) { fprintf(stderr, " %x", sp[j]); n++; }
    fprintf(stderr, "\n"); return spies[k].host;
}
void user_front(bool on); bool drive_on; void drive_input(u32 msg, u32 wp, u32 lp, int x, int y);
static int px, py;
static void m(u32 msg, u32 wp, int x, int y) { px = x; py = y; drive_input(msg, wp, y << 16 | (x & 0xffff), x, y); }
static void key(int vk, bool down) { u32 scan = vk; u32 lp = 1 | scan << 16 | (vk >= 0x21 && vk <= 0x2e ? 1 << 24 : 0) | (down ? 0 : 0xc0000000u); drive_input(down ? 0x100 : 0x101, vk, lp, 0, 0); }
static void combo(const int *m, int n, int vk) { for (int k = 0; k < n; k++) key(m[k], true); usleep(60000); key(vk, true); usleep(80000); key(vk, false); usleep(40000); for (int k = n; k--;) key(m[k], false); }
static void ch(int c) {                                  // as a US keyboard does
    static const char plain[] = "`-=[]\\;',./ ", shifted[] = "~_+{}|:\"<>? ", digits[] = ")!@#$%^&*("; static const u8 vks[] = {0xc0, 0xbd, 0xbb, 0xdb, 0xdd, 0xdc, 0xba, 0xde, 0xbc, 0xbe, 0xbf, 0x20};
    const char *q; int vk = 0; bool up = false;
    if (isalnum(c)) { vk = toupper(c); up = isupper(c); } else if ((q = strchr(plain, c))) vk = vks[q - plain];
    else if ((q = strchr(shifted, c))) { vk = vks[q - shifted]; up = true; } else if ((q = strchr(digits, c))) { vk = '0' + (int)(q - digits); up = true; }
    if (up) { key(0x10, true); usleep(15000); }
    drive_input(0x102, c, vk, 0, 0); key(vk, true); usleep(25000); key(vk, false); usleep(20000);
    if (up) { key(0x10, false); usleep(15000); }
}
static void *run(void *f) {
    char l[1100]; FILE *h; while (!(h = fopen(f, "r"))) usleep(100000); if (env("CIV_DRIVE_AT")) fseek(h, atol(env("CIV_DRIVE_AT")), SEEK_SET);   // the program started itself again
    for (;;) {
        if (!fgets(l, sizeof l, h)) { clearerr(h); usleep(30000); continue; }
        l[strcspn(l, "\n")] = 0; int a = 0, b = 0, c = 0, d = 0; char w[16] = ""; sscanf(l, "%15s", w); sscanf(l, "%*s %i %i %i %i", &a, &b, &c, &d); const char *r = strchr(l, ' '); r = r ? r + 1 : "";
        logf_("[drive] %s", l); { char at[24]; snprintf(at, sizeof at, "%ld", ftell(h)); setenv("CIV_DRIVE_AT", at, 1); }
        bool rc = !strcmp(w, "rclick");
        if (!strcmp(w, "move")) m(0x200, 0, a, b);
        else if (!strcmp(w, "click") || rc) { m(0x200, 0, a - 1, b); usleep(60000); m(0x200, 0, a, b); usleep(120000); m(rc ? 0x204 : 0x201, rc ? 2 : 1, a, b); usleep(90000); m(rc ? 0x205 : 0x202, 0, a, b); usleep(90000); }
        else if (!strcmp(w, "dbl")) { m(0x200, 0, a, b); usleep(90000); m(0x201, 1, a, b); usleep(40000); m(0x202, 0, a, b); usleep(40000); m(0x203, 1, a, b); usleep(40000); m(0x202, 0, a, b); }
        else if (!strcmp(w, "drag")) { m(0x200, 0, a, b); usleep(90000); m(0x201, 1, a, b); for (int k = 1; k <= 20; k++) { usleep(20000); m(0x200, 1, a + (c - a) * k / 20, b + (d - b) * k / 20); } usleep(60000); m(0x202, 0, c, d); }
        else if (!strcmp(w, "key")) { drive_input(0x102, a == 13 || a == 27 || a == 8 || a == 32 ? a : 0, a, 0, 0); key(a, true); usleep(80000); key(a, false); usleep(50000); }
        else if (!strcmp(w, "combo")) { int v[3] = {a, b, c}, n = c ? 2 : 1; combo(v, n, c ? c : b); }
        else if (!strcmp(w, "peek")) {                      // peek d6f5ec 0 8 : follows the pointers, shows 4 words
            u32 p = 0; char *q = l + 5; for (bool first = true; *q; first = false) { char *e; u32 v = strtoul(q, &e, 16); if (e == q) break; q = e; p = first ? v : r32(p) + v; }
            guest_lock(); fprintf(stderr, "[peek] %08x: %08x %08x %08x %08x (%s)\n", p, r32(p), r32(p + 4), r32(p + 8), r32(p + 12), where(r32(p))); guest_unlock();
        }
        else if (!strcmp(w, "spy")) { u32 g = strtoul(r, NULL, 16); if (g && nspy < 400 && code_at(g)) { guest_lock(); spies[nspy].at = g; spies[nspy++].host = code_set(g, rt_spy); guest_unlock(); } else logf_("[spy] nothing at %08x", g); }
        else if (!strcmp(w, "interp")) { extern int interp_log; interp_log = atoi(r); }
        else if (!strcmp(w, "find")) { u32 v = strtoul(r, NULL, 16); int n = 0; guest_lock(); for (u32 p = 0x20000000; p < 0x48000000 && n < 8; p += 4) if (r32(p) == v) { fprintf(stderr, "[find] %08x\n", p); n++; } guest_unlock(); }
        else if (!strcmp(w, "down")) key(a, true); else if (!strcmp(w, "up")) key(a, false);
        else if (!strcmp(w, "type")) for (; *r; r++) ch(*r);
        else if (!strcmp(w, "trace")) trace = a;
        else if (!strcmp(w, "nan")) { extern int fptrap; fptrap = a; }
        else if (!strcmp(w, "front")) user_front(a);         // the player switches to another program (0) and back (1)
        else if (!strcmp(w, "wheel")) { m(0x200, 0, b, c); usleep(60000); for (int k = 0; k < abs(a); k++) { m(0x20a, (u32)(a > 0 ? 120 : -120) << 16, b, c); usleep(40000); } }
        else if (!strcmp(w, "pinch")) { void mac_pinch(double m); mac_pinch(atof(r)); }
        else if (!strcmp(w, "wait")) usleep(a * 1000);
        else if (!strcmp(w, "shot") || !strcmp(w, "frame")) { snprintf(drive_shot, sizeof drive_shot, "%s", r); drive_want = *w == 's' ? 1 : 2; for (int k = 0; k < 300 && drive_want; k++) usleep(20000); }
    }
}
void drive_start(void) { const char *f = env("CIV_DRIVE"); if (!f) return; drive_on = true; pthread_t t; pthread_create(&t, NULL, run, (void *)f); }
