// SPDX-License-Identifier: GPL-3.0-or-later
// Compares interp.cpp's MMX with a real one: prints a digest per instruction, once from the interpreter (arm64), once from the
// machine (x86_64, run by Rosetta). Developer's test only; see mmx.sh.
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <sys/mman.h>
#include <initializer_list>
typedef uint64_t u64; typedef uint8_t u8;
static u64 seed = 88172645463325252ull;
static u64 rnd() { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; static const u64 odd[] = {0, ~0ull, 0x8000800080008000ull, 0x7fff7fff7fff7fffull, 0x80ff7f0180ff7f01ull, 0x8000000080000000ull, 5, 17, 33, 70}; return seed % 5 == 0 ? odd[seed / 5 % 10] : seed; }
static const u8 two[] = {0x60,0x61,0x62,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x6b,0x6f,0x74,0x75,0x76,0xd1,0xd2,0xd3,0xd5,0xd8,0xd9,0xdb,0xdc,0xdd,0xdf,0xe1,0xe2,0xe5,0xe8,0xe9,0xeb,0xec,0xed,0xef,0xf1,0xf2,0xf3,0xf5,0xf8,0xf9,0xfa,0xfc,0xfd,0xfe};
u64 step(const u8 *code, int n, u64 a, u64 b);               // mm0 = a, mm1 = b, one instruction on them, mm0
int main() {
    auto show = [](const char *what, int op, const u8 *code, int n) { u64 h = 0; for (int k = 0; k < 4000; k++) { u64 a = rnd(), b = rnd(); if (op >= 0xd1 && op <= 0xf3 && (op & 15) < 4 && k % 2) b %= 70; h = h * 1099511628211ull ^ step(code, n, a, b); } printf("%s %02x %016llx\n", what, op, h); };
    for (u8 op : two) { u8 c[3] = {0x0f, op, 0xc1}; show("mm", op, c, 3); }
    for (int w = 0x71; w <= 0x73; w++) for (int kind : {2, 4, 6}) for (int by : {0, 1, 7, 8, 15, 16, 31, 32, 63, 64, 200}) { if (w == 0x73 && kind == 4) continue; u8 c[4] = {0x0f, (u8)w, (u8)(0xc0 | kind << 3), (u8)by}; show("by", w * 0x1000 + kind * 256 + by, c, 4); }
}
#ifdef __x86_64__
u64 step(const u8 *code, int n, u64 a, u64 b) {
    static u8 *p = (u8 *)mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE | MAP_JIT, -1, 0);
    // movq mm0, rdi; movq mm1, rsi; <code>; movq rax, mm0; emms; ret
    static u8 last[8]; static int ln;
    if (ln != n || memcmp(last, code, n)) { memcpy(last, code, n); ln = n; munmap(p, 4096); p = (u8 *)mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE | MAP_JIT, -1, 0); u8 *q = p; auto put = [&](const u8 *s, int m) { memcpy(q, s, m); q += m; }; const u8 in[] = {0x48,0x0f,0x6e,0xc7,0x48,0x0f,0x6e,0xce}, out[] = {0x48,0x0f,0x7e,0xc0,0x0f,0x77,0xc3}; put(in, 8); put(code, n); put(out, 7); }
    return ((u64(*)(u64, u64))p)(a, b);
}
#else
#include "../runtime/interp.cpp"

u64 step(const u8 *code, int n, u64 a, u64 b) {
    static Ctx c; Machine m = {&c, c.r}; const u32 at = 0x20000000; memcpy(M + at, code, n);
    Insn i; Decoder(M + at, M + at + 16, at, i).decode(); if (i.op != SIMD || i.len != n) { printf("decode %02x\n", code[1]); exit(1); }
    m.mm[0] = a; m.mm[1] = b; if (!m.mmx(i, at)) { printf("unknown %02x\n", code[1]); exit(1); } return m.mm[0];
}
#endif
