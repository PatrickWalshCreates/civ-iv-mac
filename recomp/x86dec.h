// SPDX-License-Identifier: GPL-3.0-or-later
// Decoder for the 32-bit x86 code compilers emit: integer, x87, SSE and SSE2. MMX, 3DNow! and later ones are recognised
// (length only): the runtime's cpuid offers none of them, nor SSE, to translated code; mods' libraries built with newer
// compilers use SSE2 without asking. (Code written at run time may have MMX, see interp.cpp.)
#pragma once
#include <cstdint>
#include <cstring>

enum Op : uint8_t {
    BAD, ADD, OR, ADC, SBB, AND, SUB, XOR, CMP, TEST, MOV, MOVZX, MOVSX, LEA, XCHG, INC, DEC, NOT, NEG, MUL, IMUL1, IMUL, DIV, IDIV,
    ROL, ROR, RCL, RCR, SHL, SHR, SAR, SHLD, SHRD, PUSH, POP, PUSHA, POPA, PUSHF, POPF, SAHF, LAHF, CWDE, CDQ, NOP,
    JCC, JMP, JMPI, CALL, CALLI, RET, LOOP, LOOPE, LOOPNE, JECXZ, SETCC, CMOV, LEAVE, ENTER, XLAT, BSWAP, BT, BTS, BTR, BTC,
    BSF, BSR, XADD, CMPXCHG, CMPXCHG8B, MOVS, CMPS, STOS, LODS, SCAS, CLC, STC, CMC, CLD, STD, INT, INT3, RDTSC, CPUID, FPU, SIMD
};
enum Kind : uint8_t { NONE, REG, MEM, IMM };
struct Operand {
    Kind k = NONE;
    uint8_t size = 4;          // bytes
    int8_t reg = -1;           // REG: 0..7; size 1: al cl dl bl ah ch dh bh.  MEM: base
    int8_t index = -1;
    uint8_t scale = 0;         // shift
    uint32_t v = 0;            // immediate or displacement
};
struct Insn {
    uint32_t addr = 0;
    uint8_t len = 0, cc = 0, rep = 0, seg = 0;    // rep 0xf3/0xf2; seg 0x64/0x65
    Op op = BAD;
    uint8_t esc = 0, modrm = 0;                   // FPU: escape byte & 7, modrm
    uint8_t size = 4;                             // operand size
    uint8_t sop = 0, pfx = 0, imm = 0;            // SIMD: second opcode byte (0: a later set), 0/0x66/0xf3/0xf2, immediate
    Operand o[3];
    uint8_t dispOff = 0, immOff = 0;              // offsets of 32-bit fields, for relocations
    uint32_t next() const { return addr + len; }
    bool ends() const { return op == JMP || op == JMPI || op == RET || op == BAD || op == INT3; }
};

struct Decoder {
    const uint8_t *p, *s, *e;
    Insn &i;
    bool ok = true, o16 = false;
    Decoder(const uint8_t *b, const uint8_t *end, uint32_t addr, Insn &out) : p(b), s(b), e(end), i(out) { i = Insn(); i.addr = addr; }
    uint8_t u8() { if (p >= e) { ok = false; return 0; } return *p++; }
    uint16_t u16() { uint16_t a = u8(); return a | u8() << 8; }
    uint32_t u32() { uint32_t a = u16(); return a | (uint32_t)u16() << 16; }
    static Operand reg(int r, int size) { Operand o; o.k = REG; o.reg = r; o.size = size; return o; }
    static Operand imm(uint32_t v, int size) { Operand o; o.k = IMM; o.v = v; o.size = size; return o; }
    Operand immz(int size) { if (size == 4) { i.immOff = p - s; return imm(u32(), 4); } return imm(u16(), 2); }
    Operand rm(int size) {                        // modrm already in i.modrm
        int mod = i.modrm >> 6, r = i.modrm & 7;
        if (mod == 3) return reg(r, size);
        Operand o;
        o.k = MEM; o.size = size;
        if (r == 4) {
            uint8_t sib = u8();
            o.scale = sib >> 6;
            o.index = (sib >> 3 & 7) == 4 ? -1 : sib >> 3 & 7;
            r = sib & 7;
        }
        o.reg = r;
        if (mod == 0 && r == 5) { o.reg = -1; i.dispOff = p - s; o.v = u32(); }
        else if (mod == 1) o.v = (uint32_t)(int8_t)u8();
        else if (mod == 2) { i.dispOff = p - s; o.v = u32(); }
        return o;
    }
    void m() { i.modrm = u8(); }
    int r() const { return i.modrm >> 3 & 7; }

    bool decode() {
        uint8_t b;
        for (;;) {
            b = u8();
            if (b == 0x66) o16 = true;
            else if (b == 0xf2 || b == 0xf3) i.rep = b;
            else if (b == 0x64 || b == 0x65) i.seg = b;
            else if (b == 0x2e || b == 0x36 || b == 0x3e || b == 0x26 || b == 0xf0) ;
            else break;
            if (p - s > 8) return false;
        }
        int z = o16 ? 2 : 4;
        i.size = z;
        one(b, z);
        if (i.op == BAD || p - s > 15) ok = false;
        i.len = p - s;
        if (!ok) i.op = BAD;
        return ok;
    }
    void one(uint8_t b, int z) {
        int w = b & 1 ? z : 1;
        if (b < 0x40 && (b & 7) < 6) {
            i.op = Op(ADD + (b >> 3)); i.size = w;
            switch (b & 7) {
            case 0: case 1: m(); i.o[0] = rm(w); i.o[1] = reg(r(), w); break;
            case 2: case 3: m(); i.o[1] = rm(w); i.o[0] = reg(r(), w); break;
            case 4: i.o[0] = reg(0, 1); i.o[1] = imm(u8(), 1); break;
            case 5: i.o[0] = reg(0, z); i.o[1] = immz(z); break;
            }
            return;
        }
        if (b >= 0x40 && b < 0x50) { i.op = b < 0x48 ? INC : DEC; i.o[0] = reg(b & 7, z); return; }
        if (b >= 0x50 && b < 0x60) { i.op = b < 0x58 ? PUSH : POP; i.o[0] = reg(b & 7, z); return; }
        if (b >= 0x70 && b < 0x80) { i.op = JCC; i.cc = b & 15; int8_t d = u8(); i.o[0] = imm(i.addr + (p - s) + d, 4); return; }
        if (b >= 0xb0 && b < 0xb8) { i.op = MOV; i.size = 1; i.o[0] = reg(b & 7, 1); i.o[1] = imm(u8(), 1); return; }
        if (b >= 0xb8 && b < 0xc0) { i.op = MOV; i.o[0] = reg(b & 7, z); i.o[1] = immz(z); return; }
        if (b >= 0x91 && b < 0x98) { i.op = XCHG; i.o[0] = reg(0, z); i.o[1] = reg(b & 7, z); return; }
        if (b >= 0xd8 && b < 0xe0) {
            static const uint8_t msize[8][8] = {{4,4,4,4,4,4,4,4},{4,0,4,4,28,2,28,2},{4,4,4,4,4,4,4,4},{4,4,4,4,0,10,0,10},
                {8,8,8,8,8,8,8,8},{8,8,8,8,108,0,108,2},{2,2,2,2,2,2,2,2},{2,2,2,2,10,8,10,8}};
            m(); i.op = FPU; i.esc = b & 7;
            if (i.modrm < 0xc0) { int n = msize[b & 7][r()]; i.o[0] = rm(n); if (!n) i.op = BAD; }
            return;
        }
        switch (b) {
        case 0x60: i.op = PUSHA; return;
        case 0x61: i.op = POPA; return;
        case 0x68: i.op = PUSH; i.o[0] = immz(z); return;
        case 0x6a: i.op = PUSH; i.o[0] = imm((uint32_t)(int8_t)u8(), z); return;
        case 0x69: m(); i.op = IMUL; i.o[0] = reg(r(), z); i.o[1] = rm(z); i.o[2] = immz(z); return;
        case 0x6b: m(); i.op = IMUL; i.o[0] = reg(r(), z); i.o[1] = rm(z); i.o[2] = imm((uint32_t)(int8_t)u8(), z); return;
        case 0x80: case 0x81: case 0x83:
            m(); i.op = Op(ADD + r()); i.size = w; i.o[0] = rm(w);
            i.o[1] = b == 0x81 ? immz(z) : imm(b == 0x83 ? (uint32_t)(int8_t)u8() : u8(), w); return;
        case 0x84: case 0x85: m(); i.op = TEST; i.size = w; i.o[0] = rm(w); i.o[1] = reg(r(), w); return;
        case 0x86: case 0x87: m(); i.op = XCHG; i.size = w; i.o[0] = rm(w); i.o[1] = reg(r(), w); return;
        case 0x88: case 0x89: m(); i.op = MOV; i.size = w; i.o[0] = rm(w); i.o[1] = reg(r(), w); return;
        case 0x8a: case 0x8b: m(); i.op = MOV; i.size = w; i.o[1] = rm(w); i.o[0] = reg(r(), w); return;
        case 0x8d: m(); if (i.modrm >= 0xc0) return; i.op = LEA; i.o[0] = reg(r(), z); i.o[1] = rm(z); return;
        case 0x8f: m(); if (r()) return; i.op = POP; i.o[0] = rm(z); return;
        case 0x90: i.op = NOP; return;
        case 0x98: i.op = CWDE; return;
        case 0x99: i.op = CDQ; return;
        case 0x9b: i.op = NOP; return;
        case 0x9c: i.op = PUSHF; return;
        case 0x9d: i.op = POPF; return;
        case 0x9e: i.op = SAHF; return;
        case 0x9f: i.op = LAHF; return;
        case 0xa0: case 0xa1: case 0xa2: case 0xa3: {
            Operand o; o.k = MEM; o.size = w; i.dispOff = p - s; o.v = u32();
            i.op = MOV; i.size = w; i.o[b >> 1 & 1 ? 0 : 1] = o; i.o[b >> 1 & 1 ? 1 : 0] = reg(0, w); return; }
        case 0xa4: case 0xa5: i.op = MOVS; i.size = w; return;
        case 0xa6: case 0xa7: i.op = CMPS; i.size = w; return;
        case 0xa8: i.op = TEST; i.size = 1; i.o[0] = reg(0, 1); i.o[1] = imm(u8(), 1); return;
        case 0xa9: i.op = TEST; i.o[0] = reg(0, z); i.o[1] = immz(z); return;
        case 0xaa: case 0xab: i.op = STOS; i.size = w; return;
        case 0xac: case 0xad: i.op = LODS; i.size = w; return;
        case 0xae: case 0xaf: i.op = SCAS; i.size = w; return;
        case 0xc0: case 0xc1: case 0xd0: case 0xd1: case 0xd2: case 0xd3: {
            static const Op sh[8] = {ROL, ROR, RCL, RCR, SHL, SHR, SHL, SAR};
            m(); i.op = sh[r()]; i.size = w; i.o[0] = rm(w);
            i.o[1] = b < 0xd0 ? imm(u8() & 31, 1) : b < 0xd2 ? imm(1, 1) : reg(1, 1); return; }
        case 0xc2: i.op = RET; i.o[0] = imm(u16(), 2); return;
        case 0xc3: i.op = RET; i.o[0] = imm(0, 2); return;
        case 0xc6: case 0xc7: m(); if (r()) return; i.op = MOV; i.size = w; i.o[0] = rm(w); i.o[1] = w == 1 ? imm(u8(), 1) : immz(z); return;
        case 0xc8: i.op = ENTER; i.o[0] = imm(u16(), 2); if (u8()) i.op = BAD; return;
        case 0xc9: i.op = LEAVE; return;
        case 0xcc: i.op = INT3; return;
        case 0xcd: i.op = INT; i.o[0] = imm(u8(), 1); return;
        case 0xd7: i.op = XLAT; return;
        case 0xe0: case 0xe1: case 0xe2: case 0xe3: {
            static const Op l[4] = {LOOPNE, LOOPE, LOOP, JECXZ};
            i.op = l[b & 3]; int8_t d = u8(); i.o[0] = imm(i.addr + (p - s) + d, 4); return; }
        case 0xe8: case 0xe9: { if (o16) return; i.op = b == 0xe8 ? CALL : JMP; uint32_t d = u32(); i.o[0] = imm(i.addr + (p - s) + d, 4); return; }
        case 0xeb: { i.op = JMP; int8_t d = u8(); i.o[0] = imm(i.addr + (p - s) + d, 4); return; }
        case 0xf5: i.op = CMC; return;
        case 0xf8: i.op = CLC; return;
        case 0xf9: i.op = STC; return;
        case 0xfc: i.op = CLD; return;
        case 0xfd: i.op = STD; return;
        case 0xf6: case 0xf7: {
            static const Op g[8] = {TEST, TEST, NOT, NEG, MUL, IMUL1, DIV, IDIV};
            m(); i.op = g[r()]; i.size = w; i.o[0] = rm(w);
            if (r() < 2) i.o[1] = w == 1 ? imm(u8(), 1) : immz(z);
            return; }
        case 0xfe: m(); if (r() > 1) return; i.op = r() ? DEC : INC; i.size = 1; i.o[0] = rm(1); return;
        case 0xff:
            m();
            switch (r()) {
            case 0: i.op = INC; i.o[0] = rm(z); return;
            case 1: i.op = DEC; i.o[0] = rm(z); return;
            case 2: if (z == 4) i.op = CALLI; i.o[0] = rm(4); return;
            case 4: if (z == 4) i.op = JMPI; i.o[0] = rm(4); return;
            case 6: i.op = PUSH; i.o[0] = rm(z); return;
            }
            return;
        case 0x0f: two(z); return;
        }
    }
    void two(int z) {
        uint8_t b = u8();
        int w = b & 1 ? z : 1;
        if (b >= 0x40 && b < 0x50) { m(); i.op = CMOV; i.cc = b & 15; i.o[0] = reg(r(), z); i.o[1] = rm(z); return; }
        if (b >= 0x80 && b < 0x90) { i.op = JCC; i.cc = b & 15; uint32_t d = u32(); i.o[0] = imm(i.addr + (p - s) + d, 4); return; }
        if (b >= 0x90 && b < 0xa0) { m(); i.op = SETCC; i.cc = b & 15; i.size = 1; i.o[0] = rm(1); return; }
        if (b >= 0xc8 && b < 0xd0) { i.op = BSWAP; i.o[0] = reg(b & 7, 4); return; }
        switch (b) {
        case 0x31: i.op = RDTSC; return;
        case 0xa2: i.op = CPUID; return;
        case 0x0d: case 0x18: case 0x1f: m(); rm(4); i.op = NOP; return;
        case 0xa3: case 0xab: case 0xb3: case 0xbb: m(); i.op = b == 0xa3 ? BT : b == 0xab ? BTS : b == 0xb3 ? BTR : BTC; i.o[0] = rm(z); i.o[1] = reg(r(), z); return;
        case 0xba: { m(); if (r() < 4) return; i.op = Op(BT + r() - 4); i.o[0] = rm(z); i.o[1] = imm(u8() & (z * 8 - 1), 1); return; }
        case 0xa4: case 0xa5: case 0xac: case 0xad:
            m(); i.op = b < 0xa8 ? SHLD : SHRD; i.o[0] = rm(z); i.o[1] = reg(r(), z); i.o[2] = b & 1 ? reg(1, 1) : imm(u8() & 31, 1); return;
        case 0xaf: m(); i.op = IMUL; i.o[0] = reg(r(), z); i.o[1] = rm(z); i.o[2] = Operand(); return;
        case 0xb0: case 0xb1: m(); i.op = CMPXCHG; i.size = w; i.o[0] = rm(w); i.o[1] = reg(r(), w); return;
        case 0xc0: case 0xc1: m(); i.op = XADD; i.size = w; i.o[0] = rm(w); i.o[1] = reg(r(), w); return;
        case 0xc7: m(); if (r() != 1 || i.modrm >= 0xc0) return; i.op = CMPXCHG8B; i.o[0] = rm(8); return;
        case 0xb6: case 0xb7: case 0xbe: case 0xbf: m(); i.op = b < 0xb8 ? MOVZX : MOVSX; i.o[0] = reg(r(), z); i.o[1] = rm(b & 1 ? 2 : 1); return;
        case 0xbc: case 0xbd: m(); i.op = b & 1 ? BSR : BSF; i.o[0] = reg(r(), z); i.o[1] = rm(z); return;
        case 0x77: i.op = NOP; return;            // emms: the x87 and MMX registers are kept apart here
        case 0x0e: i.op = SIMD; return;
        case 0x0f: m(); rm(8); u8(); i.op = SIMD; return;
        }
        bool simd = (b >= 0x10 && b < 0x18) || (b >= 0x28 && b < 0x30) || (b >= 0x50 && b < 0x80) || b == 0xae || b == 0xc2 || b == 0xc3 ||
                    b == 0xc4 || b == 0xc5 || b == 0xc6 || b >= 0xd0;
        if (b == 0x38 || b == 0x3a) { u8(); m(); i.o[0] = rm(16); if (b == 0x3a) u8(); i.op = SIMD; return; }
        if (!simd) return;
        m(); i.o[0] = rm(8); i.sop = b; i.pfx = i.rep ? i.rep : o16 ? 0x66 : 0;
        if (b >= 0x70 && b <= 0x73 || b == 0xc2 || (b >= 0xc4 && b <= 0xc6)) i.imm = u8();
        i.op = SIMD;
    }
};
