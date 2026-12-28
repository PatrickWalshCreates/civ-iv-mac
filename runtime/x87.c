// SPDX-License-Identifier: GPL-3.0-or-later
// The rarer x87 instructions, on doubles. fp[0] is ST(0); a push moves fp down.
#include "rt.h"
#include <math.h>

#define ST(k) c->fp[k]
void c_fxam(Ctx *c) {
    double d = ST(0);
    int s = signbit(d) ? 0x200 : 0, k = isnan(d) ? 0x100 : isinf(d) ? 0x500 : d == 0 ? 0x4000 : fpclassify(d) == FP_SUBNORMAL ? 0x4400 : 0x400;
    c->fsw = s | k;
}
void c_f2xm1(Ctx *c) { ST(0) = expm1(ST(0) * M_LN2); }
void c_fyl2x(Ctx *c) { ST(1) = ST(1) * log2(ST(0)); c->fp++; }
void c_fyl2xp1(Ctx *c) { ST(1) = ST(1) * (log1p(ST(0)) / M_LN2); c->fp++; }
void c_fptan(Ctx *c) { ST(0) = tan(ST(0)); c->fp--; ST(0) = 1; c->fsw &= ~0x400; }
void c_fpatan(Ctx *c) { ST(1) = atan2(ST(1), ST(0)); c->fp++; }
void c_fsin(Ctx *c) { ST(0) = sin(ST(0)); c->fsw &= ~0x400; }
void c_fcos(Ctx *c) { ST(0) = cos(ST(0)); c->fsw &= ~0x400; }
void c_fsincos(Ctx *c) { double a = ST(0); ST(0) = sin(a); c->fp--; ST(0) = cos(a); c->fsw &= ~0x400; }
void c_fscale(Ctx *c) { double n = trunc(ST(1)); ST(0) = n > 5000 ? ST(0) * INFINITY : n < -5000 ? ST(0) * 0 : ldexp(ST(0), (int)n); }
void c_fxtract(Ctx *c) {
    double a = ST(0); int e = 0;
    if (a == 0) { ST(0) = -INFINITY; c->fp--; ST(0) = a; return; }
    double m = frexp(a, &e);
    ST(0) = e - 1; c->fp--; ST(0) = m * 2;
}
// complete in one step; C0 C3 C1 hold the low bits of the quotient
static void rem_(Ctx *c, double r, double q) {
    int n = (int)fmod(fabs(q), 8);
    ST(0) = r;
    c->fsw = (n & 4 ? 0x100 : 0) | (n & 2 ? 0x4000 : 0) | (n & 1 ? 0x200 : 0);
}
void c_fprem(Ctx *c) { double r = fmod(ST(0), ST(1)); rem_(c, r, trunc((ST(0) - r) / ST(1) + (ST(0) / ST(1) < 0 ? -.5 : .5))); }
void c_fprem1(Ctx *c) { double r = remainder(ST(0), ST(1)); rem_(c, r, rint((ST(0) - r) / ST(1))); }
void c_fninit(Ctx *c) { c->fcw = 0x37f; c->fsw = 0; }

double ld80(const uint8_t *p) {
    uint64_t m; uint16_t se;
    memcpy(&m, p, 8); memcpy(&se, p + 8, 2);
    int e = se & 0x7fff;
    double v = e == 0x7fff ? (m << 1 ? NAN : INFINITY) : ldexp((double)m, e - 16383 - 63);
    return se & 0x8000 ? -v : v;
}
void st80(uint8_t *p, double d) {
    uint64_t m = 0; uint16_t se = signbit(d) ? 0x8000 : 0;
    if (isnan(d)) { m = 0xc000000000000000ull; se |= 0x7fff; }
    else if (isinf(d)) { m = 0x8000000000000000ull; se |= 0x7fff; }
    else if (d != 0) { int e; double f = frexp(fabs(d), &e); m = (uint64_t)ldexp(f, 64); se |= e - 1 + 16383; }
    memcpy(p, &m, 8); memcpy(p + 8, &se, 2);
}
void c_fld80(Ctx *c, uint32_t a) { c->fp--; ST(0) = ld80(M + a); }
void c_fstp80(Ctx *c, uint32_t a) { st80(M + a, ST(0)); c->fp++; }
void c_fnstenv(Ctx *c, uint32_t a) { memset(M + a, 0, 28); w32(a, c->fcw | 0xffff0000); w32(a + 4, c->fsw | 0xffff0000); w32(a + 8, 0xffffffff); }
void c_fldenv(Ctx *c, uint32_t a) { c->fcw = r16(a); c->fsw = r16(a + 4); }
void c_fnsave(Ctx *c, uint32_t a) { c_fnstenv(c, a); for (int k = 0; k < 8; k++) st80(M + a + 28 + 10 * k, ST(k)); c_fninit(c); }
void c_frstor(Ctx *c, uint32_t a) { c_fldenv(c, a); for (int k = 0; k < 8; k++) ST(k) = ld80(M + a + 28 + 10 * k); }

// A processor with x87 and nothing more: programs then take their plain code paths. Only the game's own exe also hears of MMX:
// it has no such code in its file, but Civilization IV writes some while it runs, and its windows ignore the mouse without it.
void c_cpuid(Ctx *c, uint32_t pc) {
    uint32_t n = c->r[0];
    c->r[0] = c->r[1] = c->r[2] = c->r[3] = 0;
    if (n == 0) { c->r[0] = 1; memcpy(&c->r[3], "Genu", 4); memcpy(&c->r[2], "ineI", 4); memcpy(&c->r[1], "ntel", 4); }
    else if (n == 1) { c->r[0] = 0x0f29; c->r[2] = 0x11 | (pc < 0x10000000 ? 1 << 23 : 0); }          // family 15; FPU, TSC
    else if (n == 0x80000000) c->r[0] = 0x80000000;
}
