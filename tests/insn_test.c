// SPDX-License-Identifier: GPL-3.0-or-later
// Built twice: with X64 for Rosetta, which writes the reference results; and with the runtime, which compares.
#include "cases.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#define ROUNDS 60
static uint8_t *st, *buf;
static uint64_t seed;
static uint32_t rnd(void) { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return seed >> 33; }
static uint32_t val(void) {
    static const uint32_t s[] = {0, 1, 0xffffffff, 0x80000000, 0x7fffffff, 0x80, 0x7f, 0xff, 0x8000, 0xffff, 0x100, 31};
    uint32_t k = rnd() % 3;
    return k == 0 ? s[rnd() % 12] : k == 1 ? rnd() % 300 : rnd() * 2654435761u;
}
static void setup(int k, int r) {
    seed = k * 1000003ull + r;
    for (int j = 0; j < 4; j++) { uint32_t v = val(); memcpy(st + 4 * j, &v, 4); }
    uint32_t f = 2 | 0x200 | (rnd() & 0x8c5); memcpy(st + 16, &f, 4);
    for (int j = 0; j < 1024; j++) { uint32_t v = rnd() % 4 ? 0x41414141 * (rnd() % 8 != 0) : val(); memcpy(buf + 4 * j, &v, 4); }
    for (int j = 0; j < 2; j++) { static const double s[] = {0, -0.0, 1, -1, 0.5, 2.5, 1e10, -3.75, INFINITY, 1e-3}; double d = rnd() % 2 ? s[rnd() % 10] : ((double)rnd() - 1e9) / (1 + rnd() % 100000); if (j && rnd() % 5 == 0) memcpy(&d, buf + 64, 8); memcpy(buf + 64 + 8 * j, &d, 8); }
    for (int j = 0; j < 8; j++) {                         // for xmm1 and xmm2
        static const float s[] = {0, -0.0f, 1, -1, 0.5f, 2.5f, 1e10f, -3.75f, INFINITY, NAN, 1e-3f, -3e9f}; float v = rnd() % 2 ? s[rnd() % 12] : ((int)(rnd() % 200000) - 100000) / 64.0f; double d = v;
        if (r % 3 == 0) memcpy(buf + 128 + 4 * j, &v, 4); else if (r % 3 == 1) { if (j < 4) memcpy(buf + 128 + 8 * j, &d, 8); } else { uint32_t w = rnd() % 4 ? rnd() * 2654435761u : val(); memcpy(buf + 128 + 4 * j, &w, 4); }
        if (j == 7 && rnd() % 4 == 0) memcpy(buf + 144, buf + 128, 16);
    }
    float g = rnd() % 4 ? ((int)(rnd() % 4000) - 2000) / 4.0f : rnd() % 2 ? 1e11f : -7e9f; memcpy(buf + 88, &g, 4);
}
#define SIZE (32 + 4096)
#ifdef X64
int main(int n, char **v) {
    st = mmap((void *)0x50000000, 0x3000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
    if (st == MAP_FAILED) return perror("mmap"), 1;
    buf = st + 0x1000;
    FILE *f = fopen(v[1], "wb");
    for (int k = 0; k < NCASES; k++) for (int r = 0; r < ROUNDS; r++) { setup(k, r); fns[k](); fwrite(st, 1, 32, f); fwrite(buf, 1, 4096, f); }
    fclose(f);
}
#else
#include "rt.h"
extern const u64 test_table[];
Module modules[] = {{"x86.dll", "x86.dll", 0, test_table}, {0}};
int main(int n, char **v) {
    strcpy(game_dir, v[2]);
    guest_init();
    st = M + 0x50000000; buf = st + 0x1000;
    guest_lock();
    cur = ctx_new(1 << 20);
    Module *m = module_load("x86.dll");
    if (!m) return 1;
    FILE *f = fopen(v[1], "rb");
    int bad = 0;
    for (int k = 0; k < NCASES; k++) {
        char name[16]; snprintf(name, 16, "t%d", k);
        u32 a = module_proc(m, name);
        int fails = 0;
        for (int r = 0; r < ROUNDS; r++) {
            uint8_t want[SIZE], in[32];
            if (fread(want, 1, SIZE, f) != SIZE) return puts("reference too short"), 1;
            setup(k, r); memcpy(in, st, 32);
            double *fp = cur->fp;
            guest_call(a, 0);
            u32 *w = (u32 *)want, *g = (u32 *)st;
            const char *what = NULL;
            char t[200] = "";
            for (int j = 0; j < 4; j++) if (w[j] != g[j]) what = (const char *[]){"eax", "ecx", "edx", "ebx"}[j], snprintf(t, 200, "want %08x got %08x", w[j], g[j]);
            if ((w[4] ^ g[4]) & cases[k].mask) what = "flags", snprintf(t, 200, "want %03x got %03x", w[4] & cases[k].mask, g[4] & cases[k].mask);
            if (strstr(cases[k].text, "DI") && w[5] != g[5]) what = "edi", snprintf(t, 200, "want %08x got %08x", w[5], g[5]);
            if (cur->fp != fp) what = "x87 stack", cur->fp = fp;
            for (int j = 0; j < 4096 && !what; j++) if (want[32 + j] != buf[j]) {
                double x, y; int o = j & ~7; memcpy(&x, want + 32 + o, 8); memcpy(&y, buf + o, 8);
                if (o >= 64 && o < 88 && ((isnan(x) && isnan(y)) || fabs(x - y) <= fabs(x) * 4e-16)) { j = o + 7; continue; }
                if (j >= 160 && j < 192) { float p, q; int l = j & ~3; memcpy(&p, want + 32 + l, 4); memcpy(&q, buf + l, 4); if ((isnan(x) && isnan(y)) || (isnan(p) && isnan(q))) continue; }   // which NaN is open
                if (j >= 100 && j < 110) continue;       // 80-bit format
                what = "memory"; snprintf(t, 200, "at %d want %02x got %02x (%.17g %.17g)", j, want[32 + j], buf[j], x, y);
            }
            if (what && !fails++) { u32 *q = (u32 *)in; printf("t%d  %s\n    %s %s  (in eax %08x ecx %08x edx %08x ebx %08x fl %x)\n", k, cases[k].text, what, t, q[0], q[1], q[2], q[3], q[4]); }
        }
        if (fails) bad++;
    }
    printf("%d of %d cases differ\n", bad, NCASES);
    return bad != 0;
}
#endif
