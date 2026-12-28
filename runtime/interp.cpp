// SPDX-License-Identifier: GPL-3.0-or-later
// Runs x86 code that the program itself writes while it runs (Civilization IV builds its pixel loops that way). Everything
// that is in the program's files is translated beforehand and never comes here.
#include "rt.h"
#include "../recomp/x86dec.h"

extern "C" { u32 rt_enter(Ctx *, u32); void interpret(Ctx *, u32); double ld80(const u8 *); void st80(u8 *, double);
void c_fxam(Ctx *); void c_f2xm1(Ctx *); void c_fyl2x(Ctx *); void c_fptan(Ctx *); void c_fpatan(Ctx *); void c_fsin(Ctx *); void c_fcos(Ctx *); void c_fscale(Ctx *); void c_fprem(Ctx *); }

extern "C" int interp_log; int interp_log;                                              // set by drive.c
static int interp_steps;
namespace {
struct Known { Insn i; u8 bytes[16]; };
struct Flags { bool c, z, s, o, p; };
__thread Known *known;

const u32 MAGIC_BACK = 0xfffffff0;

struct Machine {
    Ctx *c; u32 *r; Flags f = {}; u64 mm[8] = {};
    static u32 mask(int n) { return n == 4 ? 0xffffffffu : (1u << 8 * n) - 1; }
    static u32 top(u32 v, int n) { return v >> (8 * n - 1) & 1; }
    static i32 sx(u32 v, int n) { return n == 1 ? (int8_t)v : n == 2 ? (int16_t)v : (i32)v; }
    u32 addr(const Insn &i, const Operand &o) { return (i.seg == 0x64 ? c->fs : 0) + o.v + (o.reg >= 0 ? r[o.reg] : 0) + (o.index >= 0 ? r[o.index] << o.scale : 0); }
    static u32 load(u32 a, int n) { return n == 4 ? r32(a) : n == 2 ? r16(a) : M[a]; }
    static void store(u32 a, u32 v, int n) { if (n == 4) w32(a, v); else if (n == 2) w16(a, v); else M[a] = v; }
    u32 get(const Insn &i, const Operand &o) {
        if (o.k == IMM) return o.v & mask(o.size);
        if (o.k == MEM) return load(addr(i, o), o.size);
        if (o.size == 4) return r[o.reg];
        if (o.size == 2) return r[o.reg] & 0xffff;
        return o.reg < 4 ? r[o.reg] & 0xff : r[o.reg - 4] >> 8 & 0xff;
    }
    void put(const Insn &i, const Operand &o, u32 v) {
        if (o.k == MEM) store(addr(i, o), v, o.size);
        else if (o.size == 4) r[o.reg] = v;
        else if (o.size == 2) r[o.reg] = (r[o.reg] & ~0xffffu) | (v & 0xffff);
        else if (o.reg < 4) r[o.reg] = (r[o.reg] & ~0xffu) | (v & 0xff);
        else r[o.reg - 4] = (r[o.reg - 4] & ~0xff00u) | (v & 0xff) << 8;
    }
    void push(u32 v, int n = 4) { r[4] -= n; store(r[4], v, n); }
    u32 pop(int n = 4) { u32 v = load(r[4], n); r[4] += n; return v; }
    void result(u32 v, int n) { v &= mask(n); f.z = !v; f.s = top(v, n); f.p = !(__builtin_popcount(v & 0xff) & 1); }
    u32 add(u32 a, u32 b, int n, bool in) { u64 t = (u64)a + b + in; u32 v = (u32)t & mask(n); f.c = t >> (8 * n) & 1; f.o = top((a ^ v) & (b ^ v), n); result(v, n); return v; }
    u32 sub(u32 a, u32 b, int n, bool in) { u32 v = (a - b - in) & mask(n); f.c = (u64)a < (u64)b + in; f.o = top((a ^ b) & (a ^ v), n); result(v, n); return v; }
    u32 logic(u32 v, int n) { f.c = f.o = false; result(v, n); return v; }
    bool cond(int cc) {
        bool b = false;
        switch (cc >> 1) {
        case 0: b = f.o; break; case 1: b = f.c; break; case 2: b = f.z; break; case 3: b = f.c || f.z; break;
        case 4: b = f.s; break; case 5: b = f.p; break; case 6: b = f.s != f.o; break; case 7: b = f.z || f.s != f.o; break;
        }
        return b != (cc & 1);
    }
    u32 word() { return 0x202 | f.c | f.p << 2 | f.z << 6 | f.s << 7 | f.o << 11 | (c->df ? 0x400 : 0); }
    void word(u32 v) { f.c = v & 1; f.p = v >> 2 & 1; f.z = v >> 6 & 1; f.s = v >> 7 & 1; f.o = v >> 11 & 1; c->df = v >> 10 & 1; }

    u32 shift(Op op, u32 v, u32 n, int s) {
        int bits = 8 * s;
        if (!n) return v;
        u32 m = mask(s), o = v;
        switch (op) {
        case SHL: f.c = n <= (u32)bits && v >> (bits - n) & 1; v = (n < 32 ? v << n : 0) & m; f.o = top(v, s) != f.c; result(v, s); break;
        case SHR: f.c = v >> (n - 1) & 1; v = v >> n; f.o = top(o, s); result(v, s); break;
        case SAR: { i32 x = sx(v, s); f.c = x >> (n - 1) & 1; v = (u32)(x >> n) & m; f.o = false; result(v, s); break; }
        case ROL: n %= bits; if (n) v = (v << n | v >> (bits - n)) & m; f.c = v & 1; f.o = top(v, s) != f.c; break;
        case ROR: n %= bits; if (n) v = (v >> n | v << (bits - n)) & m; f.c = top(v, s); f.o = top(v ^ v << 1, s); break;
        case RCL: for (n %= bits + 1; n--;) { bool t = top(v, s); v = (v << 1 | f.c) & m; f.c = t; } f.o = top(v, s) != f.c; break;
        case RCR: for (n %= bits + 1; n--;) { bool t = v & 1; v = v >> 1 | (u32)f.c << (bits - 1); f.c = t; } f.o = top(v ^ v << 1, s); break;
        default: break;
        }
        return v;
    }

    // ---- x87
    double &st(int k) { return c->fp[k]; }
    void fpush(double d) { *--c->fp = d; }
    void compare(double a, double b) { c->fsw = a != a || b != b ? 0x4500 : a < b ? 0x100 : a == b ? 0x4000 : 0; }
    static double arith(int k, double a, double b) { return k == 0 ? a + b : k == 1 ? a * b : k == 4 ? a - b : k == 5 ? b - a : k == 6 ? a / b : b / a; }
    double rounded(double d) { int m = c->fcw >> 10 & 3; return m == 0 ? rint(d) : m == 1 ? floor(d) : m == 2 ? ceil(d) : trunc(d); }
    bool fpu(const Insn &i) {
        int k = i.modrm >> 3 & 7, n = i.modrm & 7;
        if (i.modrm < 0xc0) {
            u32 a = addr(i, i.o[0]);
            if (!(i.esc & 1)) {
                double b = i.esc == 0 ? rf(a) : i.esc == 2 ? (double)(i32)r32(a) : i.esc == 6 ? (double)(int16_t)r16(a) : 0;
                if (i.esc == 4) { u64 v = r64(a); memcpy(&b, &v, 8); }
                if (k == 2 || k == 3) { compare(st(0), b); if (k == 3) c->fp++; } else st(0) = arith(k, st(0), b);
                return true;
            }
            auto whole = [&](double lo, double hi, i64 bad) { double d = rounded(st(0)); return d >= lo && d <= hi ? (i64)d : bad; };
            switch (i.esc * 8 + k) {
            case 8: fpush(rf(a)); return true;
            case 10: case 11: wf(a, (float)st(0)); if (k == 3) c->fp++; return true;
            case 13: c->fcw = r16(a); return true;
            case 15: w16(a, c->fcw); return true;
            case 24: fpush((i32)r32(a)); return true;
            case 26: case 27: w32(a, (u32)whole(-2147483648.0, 2147483647.0, INT32_MIN)); if (k == 3) c->fp++; return true;
            case 29: fpush(ld80(M + a)); return true;
            case 31: st80(M + a, st(0)); c->fp++; return true;
            case 40: { u64 v = r64(a); double d; memcpy(&d, &v, 8); fpush(d); return true; }
            case 42: case 43: { u64 v; double d = st(0); memcpy(&v, &d, 8); w64(a, v); if (k == 3) c->fp++; return true; }
            case 47: w16(a, c->fsw); return true;
            case 56: fpush((int16_t)r16(a)); return true;
            case 58: case 59: w16(a, (u16)whole(-32768, 32767, -32768)); if (k == 3) c->fp++; return true;
            case 61: fpush((double)(i64)r64(a)); return true;
            case 63: w64(a, (u64)whole(-9223372036854775808.0, 9223372036854774784.0, INT64_MIN)); c->fp++; return true;
            }
            return false;
        }
        switch (i.esc) {
        case 0: if (k == 2 || k == 3) { compare(st(0), st(n)); if (k == 3) c->fp++; } else st(0) = arith(k, st(0), st(n)); return true;
        case 1:
            if (k == 0) { fpush(st(n)); return true; }
            if (k == 1) { double t = st(0); st(0) = st(n); st(n) = t; return true; }
            switch (i.modrm) {
            case 0xd0: return true;
            case 0xe0: st(0) = -st(0); return true; case 0xe1: st(0) = fabs(st(0)); return true;
            case 0xe4: compare(st(0), 0); return true; case 0xe5: c_fxam(c); return true;
            case 0xe8: fpush(1); return true; case 0xe9: fpush(log2(10)); return true; case 0xea: fpush(M_LOG2E); return true;
            case 0xeb: fpush(M_PI); return true; case 0xec: fpush(log10(2)); return true; case 0xed: fpush(M_LN2); return true; case 0xee: fpush(0); return true;
            case 0xf0: c_f2xm1(c); return true; case 0xf1: c_fyl2x(c); return true; case 0xf2: c_fptan(c); return true; case 0xf3: c_fpatan(c); return true;
            case 0xf8: c_fprem(c); return true; case 0xfa: st(0) = sqrt(st(0)); return true; case 0xfc: st(0) = rounded(st(0)); return true;
            case 0xfd: c_fscale(c); return true; case 0xfe: c_fsin(c); return true; case 0xff: c_fcos(c); return true;
            }
            return false;
        case 4: case 6: {                                  // st(n) = st(n) op st(0), with the r forms swapped
            if (k == 2 || k == 3) { if (i.modrm != 0xd9) return false; compare(st(0), st(1)); c->fp += 2; return true; }
            static const u8 swap[8] = {0, 1, 2, 3, 5, 4, 7, 6};
            st(n) = arith(swap[k], st(n), st(0)); if (i.esc == 6) c->fp++;
            return true; }
        case 5:
            if (k == 0) return true;
            if (k == 2 || k == 3) { st(n) = st(0); if (k == 3) c->fp++; return true; }
            if (k == 4 || k == 5) { compare(st(0), st(n)); if (k == 5) c->fp++; return true; }
            return false;
        case 2: if (i.modrm == 0xe9) { compare(st(0), st(1)); c->fp += 2; return true; } return false;
        case 3: if (i.modrm == 0xe2) return true; if (i.modrm == 0xe3) { c->fcw = 0x37f; c->fsw = 0; return true; } return false;
        case 7: if (i.modrm == 0xe0) { r[0] = (r[0] & ~0xffffu) | c->fsw; return true; } return false;
        }
        return false;
    }

    // ---- MMX
    static u64 lanes(u64 a, u64 b, int bits, auto op) { u64 v = 0, m = bits == 64 ? ~0ull : (1ull << bits) - 1; for (int k = 0; k < 64; k += bits) v |= ((u64)op(a >> k & m, b >> k & m) & m) << k; return v; }
    static i64 sg(u64 v, int bits) { return (i64)(v << (64 - bits)) >> (64 - bits); }
    static i64 clamp(i64 v, i64 lo, i64 hi) { return v < lo ? lo : v > hi ? hi : v; }
    static u64 pack(u64 a, u64 b, int from, i64 lo, i64 hi) {
        u64 v = 0; int to = from / 2, n = 64 / from;
        for (int k = 0; k < 2 * n; k++) v |= ((u64)clamp(sg((k < n ? a : b) >> from * (k % n), from), lo, hi) & ((1ull << to) - 1)) << to * k;
        return v;
    }
    static u64 unpack(u64 a, u64 b, int bits, bool high) {
        u64 v = 0, m = (1ull << bits) - 1; int n = 32 / bits, at = high ? 32 : 0;
        for (int k = 0; k < n; k++) v |= (a >> (at + bits * k) & m) << 2 * bits * k | (b >> (at + bits * k) & m) << (2 * bits * k + bits);
        return v;
    }
    static u64 shifted(u64 a, u64 n, int bits, int kind) {   // kind 2: right, 4: right with the sign, 6: left
        if (kind == 4) { if (n >= (u64)bits) n = bits - 1; return lanes(a, 0, bits, [=](u64 x, u64) { return sg(x, bits) >> n; }); }
        if (n >= (u64)bits) return 0;
        return lanes(a, 0, bits, [=](u64 x, u64) { return kind == 2 ? x >> n : x << n; });
    }
    bool mmx(const Insn &i, u32 pc) {
        if (M[pc] != 0x0f) return false;
        const u8 b = M[pc + 1]; const Operand &e = i.o[0];
        if (b == 0x77) return true;                          // emms
        u64 &d = mm[i.modrm >> 3 & 7];
        const bool r32_ = b == 0x6e || b == 0x7e, half = b >= 0x60 && b <= 0x62;
        auto src = [&]() -> u64 { return e.k == REG ? r32_ ? r[e.reg] : mm[e.reg] : r32_ || half ? r32(addr(i, e)) : r64(addr(i, e)); };
        if (b == 0x7e) { if (e.k == REG) r[e.reg] = (u32)d; else w32(addr(i, e), (u32)d); return true; }
        if (b == 0x7f) { if (e.k == REG) mm[e.reg] = d; else w64(addr(i, e), d); return true; }
        if (b >= 0x71 && b <= 0x73) {                        // shifts by a number
            int kind = i.modrm >> 3 & 7, bits = 16 << (b - 0x71);
            if (e.k != REG || (kind != 2 && kind != 6 && (kind != 4 || bits == 64))) return false;
            mm[e.reg] = shifted(mm[e.reg], M[i.next() - 1], bits, kind); return true;
        }
        if (b < 0x60 || (b > 0x6f && b < 0x74)) return false;
        const u64 s = src(); const int bits = 8 << (b & 3);
        auto usat = [](int bits) { return [=](i64 v) { return clamp(v, 0, (1ll << bits) - 1); }; };
        auto ssat = [](int bits) { return [=](i64 v) { return clamp(v, -(1ll << (bits - 1)), (1ll << (bits - 1)) - 1); }; };
        switch (b) {
        case 0x6e: case 0x6f: d = s; return true;
        case 0x60: case 0x61: case 0x62: d = unpack(d, s, bits, false); return true;
        case 0x68: case 0x69: case 0x6a: d = unpack(d, s, bits, true); return true;
        case 0x63: d = pack(d, s, 16, -128, 127); return true;
        case 0x67: d = pack(d, s, 16, 0, 255); return true;
        case 0x6b: d = pack(d, s, 32, -32768, 32767); return true;
        case 0x64: case 0x65: case 0x66: d = lanes(d, s, bits, [=](u64 x, u64 y) { return sg(x, bits) > sg(y, bits) ? ~0ull : 0; }); return true;
        case 0x74: case 0x75: case 0x76: d = lanes(d, s, bits, [](u64 x, u64 y) { return x == y ? ~0ull : 0; }); return true;
        case 0xdb: d &= s; return true; case 0xdf: d = ~d & s; return true; case 0xeb: d |= s; return true; case 0xef: d ^= s; return true;
        case 0xfc: case 0xfd: case 0xfe: d = lanes(d, s, bits, [](u64 x, u64 y) { return x + y; }); return true;
        case 0xf8: case 0xf9: case 0xfa: d = lanes(d, s, bits, [](u64 x, u64 y) { return x - y; }); return true;
        case 0xdc: case 0xdd: d = lanes(d, s, bits, [=](u64 x, u64 y) { return usat(bits)((i64)(x + y)); }); return true;
        case 0xd8: case 0xd9: d = lanes(d, s, bits, [=](u64 x, u64 y) { return usat(bits)((i64)x - (i64)y); }); return true;
        case 0xec: case 0xed: d = lanes(d, s, bits, [=](u64 x, u64 y) { return ssat(bits)(sg(x, bits) + sg(y, bits)); }); return true;
        case 0xe8: case 0xe9: d = lanes(d, s, bits, [=](u64 x, u64 y) { return ssat(bits)(sg(x, bits) - sg(y, bits)); }); return true;
        case 0xd5: d = lanes(d, s, 16, [](u64 x, u64 y) { return x * y; }); return true;
        case 0xe5: d = lanes(d, s, 16, [](u64 x, u64 y) { return sg(x, 16) * sg(y, 16) >> 16; }); return true;
        case 0xf5: d = lanes(d, s, 32, [](u64 x, u64 y) { return sg(x, 16) * sg(y, 16) + sg(x >> 16, 16) * sg(y >> 16, 16); }); return true;
        case 0xd1: case 0xd2: case 0xd3: d = shifted(d, s, bits, 2); return true;
        case 0xe1: case 0xe2: d = shifted(d, s, bits, 4); return true;
        case 0xf1: case 0xf2: case 0xf3: d = shifted(d, s, bits, 6); return true;
        }
        return false;
    }

    void string(const Insn &i) {
        int n = i.size, d = c->df ? -n : n;
        while (!i.rep || r[1]) {
            switch (i.op) {
            case MOVS: store(r[7], load(r[6], n), n); r[6] += d; r[7] += d; break;
            case STOS: store(r[7], r[0], n); r[7] += d; break;
            case LODS: { u32 v = load(r[6], n); r[0] = n == 4 ? v : (r[0] & ~mask(n)) | v; r[6] += d; break; }
            case CMPS: sub(load(r[6], n), load(r[7], n), n, false); r[6] += d; r[7] += d; break;
            default: sub(r[0] & mask(n), load(r[7], n), n, false); r[7] += d; break;
            }
            if (!i.rep) break;
            r[1]--;
            if ((i.op == CMPS || i.op == SCAS) && f.z != (i.rep == 0xf3)) break;
        }
    }

    static bool inside(u32 a) { return a >= 0x20000000 && a < 0xf0000000 && !module_at(a); }

    void run(u32 pc) {
        const u32 floor_ = r[4];                             // the frame ends with a ret that takes the word here
        if (!known) known = (Known *)calloc(4096, sizeof *known);
        for (;;) {
            Known &k = known[pc & 4095];
            if (k.i.addr != pc || !k.i.len || memcmp(k.bytes, M + pc, k.i.len)) { Decoder(M + pc, M + pc + 16, pc, k.i).decode(); memcpy(k.bytes, M + pc, 16); }
            const Insn i = k.i;
            const Operand &a = i.o[0], &b = i.o[1];
            const int n = i.size;
            u32 next = i.next();
            if (interp_steps > 0) { interp_steps--; fprintf(stderr, "[step] %08x a %08x c %08x d %08x b %08x si %08x di %08x bp %08x z%d c%d s%d st %d\n", pc, r[0], r[1], r[2], r[3], r[6], r[7], r[5], f.z, f.c, f.s, (int)(c->fp - (double *)0) & 0); }
            switch (i.op) {
            case ADD: put(i, a, add(get(i, a), get(i, b), n, false)); break;
            case ADC: put(i, a, add(get(i, a), get(i, b), n, f.c)); break;
            case SUB: put(i, a, sub(get(i, a), get(i, b), n, false)); break;
            case SBB: put(i, a, sub(get(i, a), get(i, b), n, f.c)); break;
            case CMP: sub(get(i, a), get(i, b), n, false); break;
            case AND: put(i, a, logic(get(i, a) & get(i, b), n)); break;
            case OR: put(i, a, logic(get(i, a) | get(i, b), n)); break;
            case XOR: put(i, a, logic(get(i, a) ^ get(i, b), n)); break;
            case TEST: logic(get(i, a) & get(i, b), n); break;
            case MOV: put(i, a, get(i, b)); break;
            case MOVZX: put(i, a, get(i, b)); break;
            case MOVSX: put(i, a, (u32)sx(get(i, b), b.size)); break;
            case LEA: put(i, a, b.v + (b.reg >= 0 ? r[b.reg] : 0) + (b.index >= 0 ? r[b.index] << b.scale : 0)); break;
            case XCHG: { u32 x = get(i, a), y = get(i, b); put(i, a, y); put(i, b, x); break; }
            case INC: { bool c0 = f.c; put(i, a, add(get(i, a), 1, a.size, false)); f.c = c0; break; }
            case DEC: { bool c0 = f.c; put(i, a, sub(get(i, a), 1, a.size, false)); f.c = c0; break; }
            case NOT: put(i, a, ~get(i, a)); break;
            case NEG: put(i, a, sub(0, get(i, a), n, false)); break;
            case MUL: case IMUL1: {
                u64 t = i.op == MUL ? (u64)(r[0] & mask(n)) * get(i, a) : (u64)((i64)sx(r[0], n) * sx(get(i, a), n));
                if (n == 4) { r[0] = (u32)t; r[2] = (u32)(t >> 32); }
                else if (n == 2) { r[0] = (r[0] & ~0xffffu) | (t & 0xffff); r[2] = (r[2] & ~0xffffu) | (t >> 16 & 0xffff); }
                else r[0] = (r[0] & ~0xffffu) | (t & 0xffff);
                f.c = f.o = i.op == MUL ? (t >> 8 * n) != 0 : (i64)t != sx((u32)t, n);
                break; }
            case IMUL: { i64 t = (i64)sx(get(i, b), a.size) * sx(get(i, i.o[2].k ? i.o[2] : a), a.size); put(i, a, (u32)t); f.c = f.o = t != sx((u32)t, a.size); break; }
            case DIV: case IDIV: {
                u32 d = get(i, a);
                if (!d) fatal("a division by zero in code written by the game, at %08x", pc);
                if (n == 4) {
                    u64 t = (u64)r[2] << 32 | r[0];
                    if (i.op == DIV) { r[0] = (u32)(t / d); r[2] = (u32)(t % d); } else { r[0] = (u32)((i64)t / (i32)d); r[2] = (u32)((i64)t % (i32)d); }
                } else {
                    u32 t = n == 2 ? r[2] << 16 | (r[0] & 0xffff) : r[0] & 0xffff, q, m;
                    if (i.op == DIV) { q = t / d; m = t % d; } else { i32 x = n == 2 ? (i32)t : (int16_t)t; q = (u32)(x / sx(d, n)); m = (u32)(x % sx(d, n)); }
                    if (n == 2) { r[0] = (r[0] & ~0xffffu) | (q & 0xffff); r[2] = (r[2] & ~0xffffu) | (m & 0xffff); }
                    else r[0] = (r[0] & ~0xffffu) | (q & 0xff) | (m & 0xff) << 8;
                }
                break; }
            case ROL: case ROR: case RCL: case RCR: case SHL: case SHR: case SAR: put(i, a, shift(i.op, get(i, a), get(i, b) & 31, n)); break;
            case SHLD: case SHRD: {
                u32 s = get(i, i.o[2]) & 31, x = get(i, a), y = get(i, b); if (!s || n != 4) { if (s) goto bad; break; }
                u32 v = i.op == SHLD ? x << s | y >> (32 - s) : x >> s | y << (32 - s);
                f.c = i.op == SHLD ? x >> (32 - s) & 1 : x >> (s - 1) & 1; f.o = top(x ^ v, 4); result(v, 4); put(i, a, v); break; }
            case PUSH: push(get(i, a), n); break;
            case POP: { u32 v = pop(n); put(i, a, v); break; }
            case PUSHA: { u32 sp = r[4]; for (int j = 0; j < 8; j++) push(j == 4 ? sp : r[j]); break; }
            case POPA: for (int j = 8; j--;) { u32 v = pop(); if (j != 4) r[j] = v; } break;
            case PUSHF: push(word()); break;
            case POPF: word(pop()); break;
            case SAHF: { u32 v = r[0] >> 8; f.c = v & 1; f.p = v >> 2 & 1; f.z = v >> 6 & 1; f.s = v >> 7 & 1; break; }
            case LAHF: r[0] = (r[0] & ~0xff00u) | (word() & 0xff) << 8; break;
            case CWDE: r[0] = n == 4 ? (u32)(int16_t)r[0] : (r[0] & ~0xffffu) | ((u32)(int8_t)r[0] & 0xffff); break;
            case CDQ: if (n == 4) r[2] = (u32)((i32)r[0] >> 31); else r[2] = (r[2] & ~0xffffu) | (r[0] & 0x8000 ? 0xffff : 0); break;
            case NOP: break;
            case JCC: if (cond(i.cc)) next = a.v; break;
            case JMP: next = a.v; break;
            case JMPI: next = get(i, a); break;
            case LOOP: if (--r[1]) next = a.v; break;
            case LOOPE: if (--r[1] && f.z) next = a.v; break;
            case LOOPNE: if (--r[1] && !f.z) next = a.v; break;
            case JECXZ: if (!r[1]) next = a.v; break;
            case CALL: case CALLI: {
                u32 to = get(i, a);
                if (inside(to)) { push(next); next = to; break; }
                push(MAGIC_BACK); rt_enter(c, to); break; }
            case RET: { bool end = r[4] == floor_; next = pop(); r[4] += a.v; if (end) return; break; }
            case SETCC: put(i, a, cond(i.cc)); break;
            case CMOV: if (cond(i.cc)) put(i, a, get(i, b)); break;
            case LEAVE: r[4] = r[5]; r[5] = pop(); break;
            case ENTER: push(r[5]); r[5] = r[4]; r[4] -= a.v; break;
            case XLAT: r[0] = (r[0] & ~0xffu) | M[r[3] + (r[0] & 0xff)]; break;
            case BSWAP: put(i, a, __builtin_bswap32(get(i, a))); break;
            case BT: case BTS: case BTR: case BTC: {
                if (a.k == MEM && b.k == REG) goto bad;
                u32 v = get(i, a), m = 1u << (get(i, b) & (8 * a.size - 1)); f.c = v & m;
                if (i.op != BT) put(i, a, i.op == BTS ? v | m : i.op == BTR ? v & ~m : v ^ m);
                break; }
            case BSF: case BSR: { u32 v = get(i, b); f.z = !v; if (v) put(i, a, i.op == BSF ? __builtin_ctz(v) : 31 - __builtin_clz(v)); break; }
            case MOVS: case STOS: case LODS: case CMPS: case SCAS: string(i); break;
            case CLC: f.c = false; break; case STC: f.c = true; break; case CMC: f.c = !f.c; break;
            case CLD: c->df = 0; break; case STD: c->df = 1; break;
            case FPU: if (!fpu(i)) goto bad; break;
            case SIMD: if (!mmx(i, pc)) goto bad; break;
            default: bad:
                fatal("code written by the game has an instruction this port does not know, at %08x: %02x %02x %02x %02x", pc, M[pc], M[pc + 1], M[pc + 2], M[pc + 3]);
            }
            if (!inside(next)) {                             // jumps back into the program's own code: as a call whose ret ends this frame
                if (i.op == RET) fatal("code written by the game returned to %s", where(next));
                rt_enter(c, next); return;
            }
            pc = next;
        }
    }
};
}

extern "C" void interpret(Ctx *c, u32 pc) {
    static int said;
    if (!said++) logf_("[interp] code written by the game at %08x, called from %s", pc, where(r32(c->r[4])));
    Machine m = {c, c->r};
    if (interp_log > 0) {                                    // dev: the code and what it did, for the driver's "interp" command
        interp_log--;
        fprintf(stderr, "[jit] %08x regs", pc); for (int i = 0; i < 8; i++) fprintf(stderr, " %08x", c->r[i]);
        fprintf(stderr, "\n[jitcode]"); for (int i = 0; i < 1200; i++) fprintf(stderr, " %02x", M[pc + i]);
        u32 b = c->r[5]; fprintf(stderr, "\n[jitframe]"); for (int i = -40; i < 60; i++) fprintf(stderr, " %d:%08x", i * 4, r32(b + i * 4));
        fprintf(stderr, "\n");
        interp_steps = 400; m.run(pc); interp_steps = 0; fprintf(stderr, "[jitend]\n"); return;
    }
    m.run(pc);
}
