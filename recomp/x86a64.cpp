// SPDX-License-Identifier: GPL-3.0-or-later
// Static recompiler: a 32-bit Windows program or DLL (PE) to arm64 assembly.
//
//   x86a64 <file> <name> <base or 0> <out prefix> <parts> [--seed addr] [--hook name] ...
//
// How the code is laid out
//   * Guest registers live in fixed host registers in all generated code: eax x19, ecx x20, edx x21, ebx x22, ebp x24,
//     esi x25, edi x26 (upper halves zero). x23 is esp as a host address; guest memory (x28) starts at a multiple of 4 GB,
//     so its lower half is esp itself. x27 points to the top of the x87 stack (doubles), x29 to the thread's Ctx.
//   * Every address that can be reached by a call or through a pointer has an entry f_<addr>, whose first instruction saves
//     the host return address together with esp; L_<addr>, right behind it, is the code itself. A guest call pushes the
//     guest return address and does bl f_; a guest ret checks esp against the saved one and does a host ret. Where they
//     differ (longjmp, exceptions, alloca) rt_ret finds the right place: see rt.S.
//   * x86 flags live in NZCV as after a subtraction (C clear: borrow), the byte for the parity flag in w15. Both are only
//     computed where a later instruction reads them.
//   * xmm0-7 are v8-v15. As on Windows no function keeps them for its caller; helpers in C do (see helper()).
//   * Within a basic block x87 registers are kept in d16-d31; at its end they go back to the stack in memory.
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "x86dec.h"
#include "ctx.h"
using std::string; using std::vector;

static void die(const char *f, ...) { va_list a; va_start(a, f); vfprintf(stderr, f, a); fputc('\n', stderr); exit(1); }

// ---------------------------------------------------------------- the image
struct Image {
    vector<uint8_t> file, img;
    uint32_t base = 0, entry = 0, orig = 0;
    struct Sec { uint32_t lo, hi; bool code; };
    vector<Sec> secs;
    vector<uint32_t> relocs;                         // sorted
    std::map<string, uint32_t> exports;
    std::map<uint32_t, string> imports;              // IAT slot -> dll!name
    uint32_t lo = 0, hi = 0;                         // span of the code sections
    uint32_t u32(uint32_t a) const { uint32_t v = 0; if (a - base + 4 <= img.size()) memcpy(&v, &img[a - base], 4); return v; }
    uint16_t u16(uint32_t a) const { uint16_t v; memcpy(&v, &img[a - base], 2); return v; }
    bool in(uint32_t a) const { return a - base < img.size(); }
    bool code(uint32_t a) const { if (a < lo || a >= hi) return false; for (auto &s : secs) if (s.code && a >= s.lo && a < s.hi) return true; return false; }
    bool reloc(uint32_t a) const { return std::binary_search(relocs.begin(), relocs.end(), a); }
    void load(const char *path, uint32_t want) {
        FILE *f = fopen(path, "rb");
        if (!f) die("cannot open %s", path);
        fseek(f, 0, SEEK_END); file.resize(ftell(f)); rewind(f);
        if (fread(file.data(), 1, file.size(), f) != file.size()) die("cannot read %s", path);
        fclose(f);
        auto r32 = [&](size_t o) { uint32_t v; if (o + 4 > file.size()) die("%s is damaged", path); memcpy(&v, &file[o], 4); return v; };
        auto r16 = [&](size_t o) { return (uint16_t)r32(o); };
        uint32_t pe = r32(0x3c);
        if (r32(pe) != 0x4550 || r16(pe + 4) != 0x14c) die("%s is not a 32-bit Windows program", path);
        uint32_t o = pe + 24, sec = o + r16(pe + 20), n = r16(pe + 6);
        base = orig = r32(o + 28);
        img.resize(r32(o + 56));
        for (uint32_t k = 0; k < n; k++) {
            uint32_t s = sec + 40 * k, vs = r32(s + 8), va = r32(s + 12), rs = r32(s + 16), ra = r32(s + 20), fl = r32(s + 36);
            uint32_t c = std::min(rs, (uint32_t)img.size() - va);
            if (vs && vs < c) c = std::min(c, (vs + 0xfff) & ~0xfffu);
            if (ra + (size_t)c > file.size()) die("%s is damaged", path);
            memcpy(&img[va], &file[ra], c);
            secs.push_back({va, va + std::max(vs, rs), (fl & 0x20) != 0});
        }
        auto dir = [&](int k) { return r32(o + 96 + 8 * k); };
        uint32_t delta = want ? want - base : 0;
        if (delta && !dir(5)) die("%s cannot be moved", path);
        base += delta;
        for (auto &s : secs) { s.lo += base; s.hi += base; if (s.code) { if (!lo || s.lo < lo) lo = s.lo; hi = std::max(hi, s.hi); } }
        for (uint32_t r = dir(5), end = r + r32(o + 96 + 8 * 5 + 4); r && r < end;) {
            uint32_t page = u32(base + r), len = u32(base + r + 4);
            if (!len) break;
            for (uint32_t k = 8; k < len; k += 2) {
                uint16_t e = u16(base + r + k);
                if (e >> 12 != 3) continue;
                uint32_t a = base + page + (e & 0xfff), v = u32(a) + delta;
                memcpy(&img[a - base], &v, 4);
                relocs.push_back(a);
            }
            r += len;
        }
        std::sort(relocs.begin(), relocs.end());
        entry = r32(o + 16) + base;
        if (uint32_t e = dir(0)) {
            uint32_t E = base + e, cnt = u32(E + 24), fa = base + u32(E + 28), na = base + u32(E + 32), oa = base + u32(E + 36);
            for (uint32_t k = 0; k < cnt; k++) exports[(char *)&img[u32(na + 4 * k)]] = base + u32(fa + 4 * u16(oa + 2 * k));
        }
        if (uint32_t d = dir(1)) for (d += base; u32(d + 12); d += 20) {
            string dll = (char *)&img[u32(d + 12)];
            for (auto &c : dll) c = tolower(c);
            uint32_t names = base + (u32(d) ? u32(d) : u32(d + 16)), slot = base + u32(d + 16);
            for (; u32(names); names += 4, slot += 4) {
                uint32_t v = u32(names);
                imports[slot] = dll + "!" + (v >> 31 ? "#" + std::to_string(v & 0xffff) : string((char *)&img[v + 2]));
            }
        }
    }
};

static Image im;
static bool decode(uint32_t a, Insn &i) {
    if (!im.code(a)) { i = Insn(); i.addr = a; return false; }
    Decoder d(&im.img[a - im.base], im.img.data() + im.img.size(), a, i);
    return d.decode();
}

// ---------------------------------------------------------------- finding the code
enum { START = 1, LEADER = 2, ENTRY = 4, TABLE = 8, COVERED = 16 };
static vector<uint8_t> mark;                          // per code byte
static uint8_t &mk(uint32_t a) { return mark[a - im.lo]; }
static vector<uint32_t> work;
static std::set<uint32_t> setjmps;                    // addresses of _setjmp3 in this module or its import slots
static int ntables;

static void leader(uint32_t a, bool entry) {
    if (!im.code(a)) return;
    uint8_t want = LEADER | (entry ? ENTRY : 0);
    if ((mk(a) & want) == want) return;
    mk(a) |= want;
    if (!(mk(a) & START)) work.push_back(a);
}
static bool is_target(uint32_t v) { return im.code(v); }

// the targets of jmp [reg*4 + table]; also tables counted from the end (memcpy)
static void jump_table(const Insn &i) {
    const Operand &m = i.o[0];
    if (m.k != MEM || m.index < 0 || m.scale != 2 || m.reg >= 0) return;
    auto good = [&](uint32_t t) {
        if (!im.in(t) || !im.in(t + 3)) return false;
        if (!im.relocs.empty() && !im.reloc(t)) return false;
        uint32_t v = im.u32(t);
        return im.code(v) && v - i.addr + 0x20000 < 0x40000;
    };
    uint32_t t = m.v; int n = 0;
    for (int skip = 0; skip < 8 && !good(t); skip++) t += 4;
    for (; good(t) && n < 2048; t += 4, n++) {
        if (im.code(t) && n && (mk(t) & (START | LEADER))) break;
        if (im.code(t)) for (int k = 0; k < 4; k++) mk(t + k) |= TABLE;
        leader(im.u32(t), true);
    }
    for (t = m.v - 4; good(t) && n < 2100 && im.code(t) && !(mk(t) & (START | TABLE)); t -= 4, n++) {
        for (int k = 0; k < 4; k++) mk(t + k) |= TABLE;
        leader(im.u32(t), true);
    }
    ntables++;
}

// Would the code at a pass for something a compiler wrote? Follows the straight line and one level of jumps.
static bool plausible(uint32_t a, int depth = 2) {
    Insn i;
    for (int n = 0; n < 400; n++) {
        if (!im.code(a)) return false;
        if (mk(a) & START) return true;
        if (mk(a) & TABLE) return false;
        if (!decode(a, i) || i.op == INT || i.op == SIMD) return false;
        if (i.op == INT3) return n > 0;
        if (i.op == ADD && i.size == 1 && i.o[0].k == MEM && !im.u16(a)) return false;     // zeros
        if (i.op == JMP || i.op == JCC || i.op == CALL) {
            uint32_t t = i.o[0].v;
            if (!im.code(t)) return false;
            if (depth && i.op != CALL && !plausible(t, depth - 1)) return false;
        }
        if (i.ends()) return true;
        a = i.next();
    }
    return true;
}

static void explore() {
    while (!work.empty()) {
        uint32_t a = work.back(); work.pop_back();
        while (im.code(a) && !(mk(a) & START)) {
            Insn i;
            bool ok = decode(a, i);
            mk(a) |= START;
            for (unsigned k = 0; k < std::max<unsigned>(i.len, 1) && im.code(a + k); k++) mk(a + k) |= COVERED;
            if (!ok) break;
            switch (i.op) {
            case JCC: case LOOP: case LOOPE: case LOOPNE: case JECXZ: leader(i.o[0].v, false); leader(i.next(), false); break;
            case JMP: leader(i.o[0].v, false); break;
            case CALL: leader(i.o[0].v, true); if (setjmps.count(i.o[0].v)) leader(i.next(), true); break;
            case CALLI: if (i.o[0].k == MEM && i.o[0].reg < 0 && i.o[0].index < 0 && setjmps.count(i.o[0].v)) leader(i.next(), true); break;
            case JMPI: jump_table(i); break;
            default: break;
            }
            // addresses of code among the operands
            for (int k = 0; k < 3; k++) if (i.o[k].k == IMM && i.o[k].size == 4 && i.immOff && i.op != JCC && i.op != JMP && i.op != CALL) {
                uint32_t v = i.o[k].v;
                if (!is_target(v)) continue;
                if (im.relocs.empty() ? plausible(v) : im.reloc(a + i.immOff) && !(mk(v) & TABLE)) leader(v, true);
            }
            if (i.ends()) break;
            a = i.next();
        }
        if (im.code(a) && (mk(a) & START)) mk(a) |= LEADER;
    }
}

static void find_code(const vector<uint32_t> &seeds) {
    mark.assign(im.hi - im.lo, 0);
    for (auto &e : im.imports) if (e.second.find("!_setjmp3") != string::npos) setjmps.insert(e.first);
    for (auto &e : im.exports) if (e.first == "_setjmp3") setjmps.insert(e.second);
    leader(im.entry, true);
    for (uint32_t s : seeds) leader(s, true);
    for (auto &e : im.exports) if (im.code(e.second)) leader(e.second, true);
    explore();
    // pointers in data
    if (!im.relocs.empty()) {
        for (uint32_t r : im.relocs) if (!im.code(r)) { uint32_t v = im.u32(r); if (im.code(v) && !(mk(v) & TABLE)) { leader(v, true); explore(); } }
    } else for (auto &s : im.secs) if (!s.code)
        for (uint32_t a = s.lo; a + 4 <= s.hi && im.in(a + 3); a += 4) {
            uint32_t v = im.u32(a);
            if (im.code(v) && ((mk(v) & START) || plausible(v))) { leader(v, true); explore(); }
        }
    // tables of pointers kept among the code, whatever the scan took them for
    auto between = [] { for (uint32_t r : im.relocs) if (im.code(r) && im.code(r + 3)) { uint32_t v = im.u32(r); if (im.code(v) && !(mk(v) & (TABLE | ENTRY)) && plausible(v)) { leader(v, true); explore(); } } };
    between();
    // what lies between: functions reached only in ways the scan did not see
    for (int again = 0; again < 2; again++)
        for (uint32_t a = im.lo; a < im.hi; a++) {
            if (!im.code(a) || (mk(a) & (COVERED | TABLE))) continue;
            uint8_t b = im.img[a - im.base];
            if (b == 0xcc || b == 0x90 || b == 0) continue;
            bool after = a == im.lo || (mk(a - 1) & (COVERED | TABLE)) || im.img[a - 1 - im.base] == 0xcc || im.img[a - 1 - im.base] == 0x90;
            if (after && plausible(a)) { leader(a, true); explore(); }
            else while (a + 1 < im.hi && !(mk(a + 1) & (COVERED | TABLE)) && im.img[a + 1 - im.base] != 0xcc && im.img[a + 1 - im.base] != 0x90) a++;
        }
    between();
}

// ---------------------------------------------------------------- flags
enum { FC = 1, FP = 2, FZ = 4, FS = 8, FO = 16, FALL = 31 };
static int cc_use(int cc) {
    static const uint8_t u[8] = {FO, FC, FZ, FC | FZ, FS, FP, FS | FO, FS | FO | FZ};
    return u[cc >> 1];
}
static std::map<uint32_t, uint8_t> xuse;                // ret and call instructions that pass flags on (C runtime assembly does)
static int fl_use(const Insn &i) {
    switch (i.op) {
    case RET: case CALL: { if (xuse.empty()) return 0; auto it = xuse.find(i.addr); return it == xuse.end() ? 0 : it->second; }
    case ADC: case SBB: case RCL: case RCR: case CMC: return FC;
    case JCC: case SETCC: case CMOV: return cc_use(i.cc);
    case LOOPE: case LOOPNE: return FZ;
    case PUSHF: case LAHF: return FALL;
    case CMPS: case SCAS: return i.rep ? FALL : 0;
    case FPU: if ((i.esc == 2 || i.esc == 3) && i.modrm >= 0xc0 && i.modrm < 0xe0) return FALL; return 0;
    default: return 0;
    }
}
static int fl_def(const Insn &i) {
    switch (i.op) {
    case ADD: case OR: case ADC: case SBB: case AND: case SUB: case XOR: case CMP: case TEST: case NEG: case SHLD: case SHRD:
    case SHL: case SHR: case SAR: case MUL: case IMUL1: case IMUL: case DIV: case IDIV: case XADD: case CMPXCHG: case CMPS: case SCAS: case POPF:
    case BT: case BTS: case BTR: case BTC: case BSF: case BSR: return FALL;
    case INC: case DEC: return FALL & ~FC;
    case ROL: case ROR: case RCL: case RCR: return FC | FO;
    case SAHF: return FALL & ~FO;
    case CLC: case STC: case CMC: return FC;
    case CMPXCHG8B: return FZ;
    case CALL: case CALLI: case RET: case JMPI: case INT: return FALL;         // nothing is passed in flags
    case FPU: if ((i.esc == 3 || i.esc == 7) && i.modrm >= 0xe8 && i.modrm < 0xf8) return FC | FP | FZ; return 0;
    case SIMD: return (i.sop == 0x2e || i.sop == 0x2f) && (i.pfx == 0 || i.pfx == 0x66) ? FALL : 0;     // comiss and its like
    default: return 0;
    }
}

static bool sse;                                        // the module has SSE code
struct Block { uint32_t a, end; uint32_t succ[2]; uint8_t use, def, in, out; };
static vector<Block> blocks;
static int block_at(uint32_t a) {
    auto it = std::lower_bound(blocks.begin(), blocks.end(), a, [](const Block &b, uint32_t v) { return b.a < v; });
    return it != blocks.end() && it->a == a ? it - blocks.begin() : -1;
}
static void make_blocks() {
    for (uint32_t a = im.lo; a < im.hi; a++) {
        if ((mk(a) & (LEADER | START)) != (LEADER | START) || !im.code(a)) continue;
        Block b = {a, a, {0, 0}, 0, 0, 0, 0};
        for (uint32_t p = a;;) {
            Insn i;
            decode(p, i);
            if (i.op == SIMD && i.sop) sse = true;
            b.use |= fl_use(i) & ~b.def; b.def |= fl_def(i);
            b.end = p + std::max<int>(i.len, 1);
            if (i.op == JCC || i.op == LOOP || i.op == LOOPE || i.op == LOOPNE || i.op == JECXZ) { b.succ[0] = i.o[0].v; b.succ[1] = i.next(); break; }
            if (i.op == JMP) { b.succ[0] = i.o[0].v; break; }
            if (i.ends()) break;
            p = i.next();
            if (!im.code(p) || (mk(p) & LEADER)) { b.succ[0] = p; break; }
        }
        blocks.push_back(b);
    }
    vector<int> sx(blocks.size() * 2, -1);
    for (size_t k = 0; k < blocks.size(); k++) for (int j = 0; j < 2; j++) if (blocks[k].succ[j]) sx[2 * k + j] = block_at(blocks[k].succ[j]);
    auto solve = [&] {
        for (auto &b : blocks) b.in = b.use, b.out = 0;
        for (bool changed = true; changed;) {
            changed = false;
            for (size_t k = blocks.size(); k--;) {
                Block &b = blocks[k];
                int out = 0;
                for (int j = 0; j < 2; j++) if (sx[2 * k + j] >= 0) out |= blocks[sx[2 * k + j]].in;
                int in = b.use | (out & ~b.def);
                if (out != b.out || in != b.in) { b.out = out; b.in = in; changed = true; }
            }
        }
    };
    solve();
    for (int round = 0; round < 6; round++) {              // functions that answer in the flags, or take them
        vector<std::pair<int, int>> todo; std::map<int, int> seen; bool more = false;
        auto want = [&](uint32_t a, int m) { auto &v = xuse[a]; if ((v | m) != v) { v |= m; more = true; } };
        for (auto &b : blocks) {
            vector<Insn> v;
            for (uint32_t p = b.a; p < b.end;) { Insn i; decode(p, i); v.push_back(i); p += std::max<int>(i.len, 1); }
            int live = b.out;
            for (size_t k = v.size(); k--;) {
                const Insn &i = v[k];
                if (i.op == CALL) {
                    int t = block_at(i.o[0].v);
                    if (t >= 0) { if (live) todo.push_back({t, live}); if (blocks[t].in) want(i.addr, blocks[t].in); }
                }
                live = (live & ~fl_def(i)) | fl_use(i);
            }
        }
        while (!todo.empty()) {
            auto [t, m] = todo.back(); todo.pop_back();
            int &h = seen[t]; if ((h | m) == h) continue; h |= m;
            Insn i; for (uint32_t p = blocks[t].a; p < blocks[t].end;) { decode(p, i); p += std::max<int>(i.len, 1); }
            if (i.op == RET) want(i.addr, m);
            for (int j = 0; j < 2; j++) if (sx[2 * t + j] >= 0) todo.push_back({sx[2 * t + j], m});
        }
        if (!more) break;
        for (auto &b : blocks) { b.use = b.def = 0; for (uint32_t p = b.a; p < b.end;) { Insn i; decode(p, i); b.use |= fl_use(i) & ~b.def; b.def |= fl_def(i); p += std::max<int>(i.len, 1); } }
        solve();
    }
}

// ---------------------------------------------------------------- code
static string out;
static void E(const char *f, ...) __attribute__((format(printf, 1, 2)));
static void E(const char *f, ...) {
    char b[400];
    va_list a; va_start(a, f);
    int n = vsnprintf(b, sizeof b, f, a);
    va_end(a);
    out += '\t'; out.append(b, n); out += '\n';
}
static const char *W[8] = {"w19", "w20", "w21", "w22", "w23", "w24", "w25", "w26"};
static const char *XR[8] = {"x19", "x20", "x21", "x22", "x23", "x24", "x25", "x26"};
static std::map<string, int> traps;
static int local_label;
static uint32_t chunk_lo, chunk_hi;
static int chunk_no;
static std::set<uint32_t> externs;                     // labels another part jumps to

static bool logical(uint32_t v) {                      // encodable as a 32-bit logical immediate?
    if (v == 0 || v == 0xffffffffu) return false;
    for (int s = 2; s <= 32; s *= 2) {
        uint32_t m = s == 32 ? 0xffffffffu : (1u << s) - 1, e = v & m;
        bool rep = true;
        for (int k = s; k < 32; k += s) if (((v >> k) & m) != e) rep = false;
        if (!rep) continue;
        for (int r = 0; r < s; r++) {
            uint32_t t = ((e >> r) | (e << (s - r))) & m;
            if (r == 0) t = e;
            if ((t & (t + 1)) == 0) return true;
        }
        return false;
    }
    return false;
}
static void mov_imm(const char *w, uint32_t v) {
    if (v < 0x10000) E("movz %s, #%u", w, v);
    else if ((v & 0xffff) == 0) E("movz %s, #%u, lsl #16", w, v >> 16);
    else if ((~v) < 0x10000) E("movn %s, #%u", w, ~v);
    else if ((~v & 0xffff) == 0) E("movn %s, #%u, lsl #16", w, ~v >> 16);
    else if (logical(v)) E("orr %s, wzr, #0x%x", w, v);
    else { E("movz %s, #%u", w, v & 0xffff); E("movk %s, #%u, lsl #16", w, v >> 16); }
}
static bool arith12(uint32_t v) { return v < 4096 || ((v & 0xfff) == 0 && v < 0x1000000); }
static void add_imm(const char *d, const char *s, uint32_t v) {        // 32-bit, no flags
    if (!v) { if (strcmp(d, s)) E("mov %s, %s", d, s); }
    else if (arith12(v)) E("add %s, %s, #%u", d, s, v);
    else if (arith12(-v)) E("sub %s, %s, #%u", d, s, -v);
    else { mov_imm("w17", v); E("add %s, %s, w17", d, s); }
}

// ---- memory operands. The returned text is good until w16/w17 are used again.
static uint8_t cur_seg;
static void ea(const Operand &m, const char *w) {      // the guest address into w (never w17)
    const char *b = m.reg >= 0 ? W[m.reg] : nullptr;
    if (m.index >= 0) {
        const char *x = W[m.index];
        if (b) { if (m.scale) E("add %s, %s, %s, lsl #%d", w, b, x, m.scale); else E("add %s, %s, %s", w, b, x); }
        else if (m.scale) E("lsl %s, %s, #%d", w, x, m.scale);
        else E("mov %s, %s", w, x);
        add_imm(w, w, m.v);
    } else if (b) { if (m.v) add_imm(w, b, m.v); else E("mov %s, %s", w, b); }
    else mov_imm(w, m.v);
    if (cur_seg) { if (cur_seg == 0x64) E("ldr w17, [x29, #%d]", CTX_FS); else E("mov w17, #0"); E("add %s, %s, w17", w, w); }
}
static string mem(const Operand &m, int size) {
    char t[48];
    if (!cur_seg && m.reg == 4 && m.index < 0) {
        int32_t d = (int32_t)m.v;
        if ((d >= 0 && d % size == 0 && d < 4096 * size) || (d >= -256 && d < 256)) { snprintf(t, sizeof t, "[x23, #%d]", d); return t; }
    }
    if (!cur_seg && m.reg >= 0 && m.reg != 4 && m.index < 0 && !m.v) { snprintf(t, sizeof t, "[x28, %s]", XR[m.reg]); return t; }
    ea(m, "w16");
    return "[x28, x16]";
}
// ldr/ldur are chosen by the assembler for [x23, #d]
static void load(const char *w, const string &m, int size) { E("ldr%s %s, %s", size == 1 ? "b" : size == 2 ? "h" : "", w, m.c_str()); }
static void store(const char *w, const string &m, int size) { E("str%s %s, %s", size == 1 ? "b" : size == 2 ? "h" : "", w, m.c_str()); }

// the value of an operand, zero-extended; a register's own name for 32 bits, otherwise tmp
static const char *get(const Operand &o, const char *tmp) {
    if (o.k == IMM) { mov_imm(tmp, o.size == 1 ? o.v & 0xff : o.size == 2 ? o.v & 0xffff : o.v); return tmp; }
    if (o.k == MEM) { load(tmp, mem(o, o.size), o.size); return tmp; }
    if (o.size == 4) return W[o.reg];
    if (o.size == 2) E("and %s, %s, #0xffff", tmp, W[o.reg]);
    else if (o.reg < 4) E("and %s, %s, #0xff", tmp, W[o.reg]);
    else E("ubfx %s, %s, #8, #8", tmp, W[o.reg - 4]);
    return tmp;
}
static void set_esp(const char *w) { E("add x23, x28, %s, uxtw", w); }
static void put_reg(int r, int size, const char *w) {
    if (size == 4) { if (r == 4) set_esp(w); else if (strcmp(W[r], w)) E("mov %s, %s", W[r], w); }
    else if (size == 2) { if (r == 4) { E("mov w17, w23"); E("bfi w17, %s, #0, #16", w); set_esp("w17"); } else E("bfi %s, %s, #0, #16", W[r], w); }
    else if (r < 4) E("bfi %s, %s, #0, #8", W[r], w);
    else E("bfi %s, %s, #8, #8", W[r - 4], w);
}
static void put(const Operand &o, const char *w) { if (o.k == MEM) store(w, mem(o, o.size), o.size); else put_reg(o.reg, o.size, w); }
// read, change, write: the address is computed once
struct Rmw {
    const Operand &o; string m; const char *v;
    Rmw(const Operand &op, const char *tmp) : o(op) {
        if (o.k == MEM) { m = mem(o, o.size); load(tmp, m, o.size); v = tmp; if (m == "[x28, x16]") { E("mov w14, w16"); m = "[x28, x14]"; } } else v = get(o, tmp);
    }
    void put(const char *w) { if (o.k == MEM) store(w, m, o.size); else put_reg(o.reg, o.size, w); }
    // where a 32-bit result may go directly
    const char *dst(const char *tmp) { return o.k == REG && o.size == 4 && o.reg != 4 ? W[o.reg] : tmp; }
};

// ---- x87: slots relative to x27 at the start of the block
struct Fpu {
    int base = 0; int reg[80]; bool dirty[80]; uint16_t used = 0;
    Fpu() { reset(); }
    void reset() { base = 0; used = 0; for (int k = 0; k < 80; k++) { reg[k] = -1; dirty[k] = false; } }
    int alloc() { for (int k = 0; k < 16; k++) if (!(used >> k & 1)) { used |= 1 << k; return 16 + k; } die("x87 registers"); return 0; }
    int st(int i) {
        int s = base + i + 40;
        if (reg[s] < 0) { reg[s] = alloc(); dirty[s] = false; E("ldr d%d, [x27, #%d]", reg[s], 8 * (base + i)); }
        return reg[s];
    }
    int set(int i) {                                   // ST(i) will be written whole
        int s = base + i + 40;
        if (reg[s] < 0) reg[s] = alloc();
        dirty[s] = true;
        return reg[s];
    }
    int push() { base--; if (base < -30) { base++; flush(); base--; } int s = base + 40; if (reg[s] >= 0) { used &= ~(1 << (reg[s] - 16)); reg[s] = -1; } return set(0); }
    void pop() { int s = base + 40; if (reg[s] >= 0) { used &= ~(1 << (reg[s] - 16)); reg[s] = -1; dirty[s] = false; } base++; if (base > 30) flush(); }
    void swap(int i) { st(0); st(i); int a = base + 40, b = base + i + 40; std::swap(reg[a], reg[b]); dirty[a] = dirty[b] = true; }
    void flush() {                                     // leaves NZCV alone
        for (int s = 0; s < 80; s++) if (reg[s] >= 0 && dirty[s] && s >= base + 40) E("str d%d, [x27, #%d]", reg[s], 8 * (s - 40));
        if (base > 0) E("add x27, x27, #%d", 8 * base); else if (base < 0) E("sub x27, x27, #%d", -8 * base);
        reset();
    }
};
static Fpu fp;

static void helper(const char *name, int live) {       // clobbers x0-x17 and NZCV unless flags are live
    fp.flush();
    if (live) { E("mrs x8, nzcv"); E("str x8, [x29, #%d]", CTX_NZCV); if (live & FP) E("str x15, [x29, #%d]", CTX_PF); }
    if (sse) for (int k = 0; k < 8; k += 2) E("stp q%d, q%d, [x29, #%d]", 8 + k, 9 + k, CTX_XMM + 16 * k);       // C keeps their lower halves only
    E("bl %s", name);
    if (sse) for (int k = 0; k < 8; k += 2) E("ldp q%d, q%d, [x29, #%d]", 8 + k, 9 + k, CTX_XMM + 16 * k);
    if (live) { E("ldr x8, [x29, #%d]", CTX_NZCV); E("msr nzcv, x8"); if (live & FP) E("ldr x15, [x29, #%d]", CTX_PF); }
}
static void trap(const Insn &i, const char *what) {
    traps[what]++;
    fp.flush();
    mov_imm("w17", i.addr);
    E("bl _rt_trap");
}

// ---- flags after an operation whose result (32 bits, or size bytes zero-extended) is in w
static void set_carry(const char *w) { E("eor w13, %s, #1", w); E("rmif x13, #63, #2"); }      // from bit 0
static void flags_result(const char *w, int size, int live) {          // logic: CF = OF = 0
    if (live & (FC | FZ | FS | FO)) {
        if (size == 4 || !(live & (FS | FO))) E("cmp %s, #0", w);
        else { E("lsl w13, %s, #%d", w, 32 - 8 * size); E("cmp w13, #0"); }
    }
    if (live & FP) E("mov w15, %s", w);
}

static void push_w(const char *w) { E("str %s, [x23, #-4]!", w); }

static const char *CC[16] = {"vs", "vc", "lo", "hs", "eq", "ne", "ls", "hi", "mi", "pl", "p", "np", "lt", "ge", "le", "gt"};
static const char *cond(int cc) {                      // may compute the parity into w13 without touching NZCV; then "p": see below
    return CC[cc];
}
static void parity() { E("eor w13, w15, w15, lsr #4"); E("eor w13, w13, w13, lsr #2"); E("eor w13, w13, w13, lsr #1"); }   // bit 0: odd
static bool is_par(int cc) { return cc == 10 || cc == 11; }

static bool near_(uint32_t t) { return t >= chunk_lo && t < chunk_hi && block_at(t) >= 0; }
static void jump(uint32_t t) {
    if (block_at(t) >= 0) { if (!near_(t)) externs.insert(t); E("b L_%08x", t); }
    else { mov_imm("w17", t); E("b _rt_ijmp"); }
}
static void branch(const Insn &i) {                    // conditional; falls through to i.next()
    uint32_t t = i.o[0].v;
    int cc = i.cc;
    string yes, no;
    if (i.op == JECXZ) { yes = "cbz w20, "; no = "cbnz w20, "; }
    else if (i.op == LOOP) { E("sub w20, w20, #1"); yes = "cbnz w20, "; no = "cbz w20, "; }
    else if (i.op == LOOPE || i.op == LOOPNE) {
        E("sub w20, w20, #1"); E("cset w13, %s", i.op == LOOPE ? "eq" : "ne");
        int l = local_label++;
        E("cbz w20, Lx%d", l); E("cbz w13, Lx%d", l); jump(t); out += "Lx" + std::to_string(l) + ":\n";
        return;
    } else if (is_par(cc)) { parity(); yes = cc == 10 ? "tbz w13, #0, " : "tbnz w13, #0, "; no = cc == 10 ? "tbnz w13, #0, " : "tbz w13, #0, "; }
    else { yes = string("b.") + cond(cc) + " "; no = string("b.") + cond(cc ^ 1) + " "; }
    if (near_(t) && !is_par(cc)) { char l[16]; snprintf(l, sizeof l, "L_%08x", t); E("%s%s", yes.c_str(), l); return; }
    int l = local_label++;
    E("%sLx%d", no.c_str(), l);
    jump(t);
    out += "Lx" + std::to_string(l) + ":\n";
}

static void call_seq(uint32_t ret) {                   // rt.S reads the address back from these three: always this form
    E("movz w16, #%u", ret & 0xffff); E("movk w16, #%u, lsl #16", ret >> 16); push_w("w16");
}

static void alu(const Insn &i, int live) {
    int sz = i.size, sh = 32 - 8 * sz;
    const Operand &a = i.o[0], &b = i.o[1];
    bool nzcv = live & (FC | FZ | FS | FO);
    // xor r,r and sub r,r
    if ((i.op == XOR || i.op == SUB) && a.k == REG && b.k == REG && a.reg == b.reg && sz == 4 && a.reg != 4) {
        E("mov %s, #0", W[a.reg]);
        if (nzcv) E("cmp wzr, wzr");
        if (live & FP) E("mov w15, #0");
        return;
    }
    if (i.op == TEST || i.op == CMP) {
        if (i.op == TEST) {
            if (!live) return;
            const char *x = get(a, "w8");
            if (b.k == REG && a.k == REG && a.reg == b.reg && sz == 4) { flags_result(x, 4, live); return; }
            uint32_t v = b.v & (sz == 4 ? ~0u : (1u << 8 * sz) - 1);
            if (b.k == IMM && logical(v)) {
                if (!(live & (FC | FP | FS)) && nzcv) { E("tst %s, #0x%x", x, v); return; }
                E("and w9, %s, #0x%x", x, v);
            } else { const char *y = get(b, "w10"); E("and w9, %s, %s", x, y); }
            flags_result("w9", sz, live);
            return;
        }
        if (!live) return;
        const char *x = get(a, "w8");
        bool zext = sz == 4 || !(live & (FS | FO));     // equality and unsigned order also hold on the extended values
        uint32_t v = b.v & (sz == 4 ? ~0u : (1u << 8 * sz) - 1);
        if (zext && b.k == IMM && (arith12(v) || (sz == 4 && v && arith12(-v) && v != 0x80000000u))) {
            if (arith12(v)) E("cmp %s, #%u", x, v); else E("cmn %s, #%u", x, -v);
            if (live & FP) E("sub w15, %s, #%u", x, v & 0xfff);
            return;
        }
        const char *y = get(b, "w9");
        if (x == W[4] || y == W[4]) { if (x == W[4]) { E("mov w8, w23"); x = "w8"; } if (y == W[4]) { E("mov w9, w23"); y = "w9"; } }
        if (zext) E("cmp %s, %s", x, y);
        else { E("lsl w12, %s, #%d", x, sh); E("cmp w12, %s, lsl #%d", y, sh); }
        if (live & FP) E("sub w15, %s, %s", x, y);
        return;
    }
    // esp arithmetic
    if (a.k == REG && a.reg == 4 && sz == 4 && (i.op == ADD || i.op == SUB) && b.k == IMM && !live) {
        uint32_t v = i.op == ADD ? b.v : -b.v;
        if (arith12(v)) { E("add x23, x23, #%u", v); return; }
        if (arith12(-v)) { E("sub x23, x23, #%u", -v); return; }
    }
    // the source first: it may use the address register too
    const char *y = nullptr; uint32_t v = 0; bool imm = false;
    if (b.k == IMM) {
        v = b.v & (sz == 4 ? ~0u : (1u << 8 * sz) - 1);
        bool simple = !nzcv || sz == 4;
        if (i.op == ADD || i.op == SUB) imm = simple && (arith12(v) || (arith12(-v) && !nzcv));
        else if (i.op == AND || i.op == OR || i.op == XOR) imm = logical(v);
        if (!imm) y = get(b, "w9");
    } else {
        y = get(b, "w9");
        if (y == W[4]) { E("mov w9, w23"); y = "w9"; }
    }
    Rmw d(a, "w8");
    const char *x = d.v;
    if (x == W[4]) { E("mov w8, w23"); x = "w8"; }
    const char *t = d.dst("w10");
    switch (i.op) {
    case ADD: case SUB: {
        bool add = i.op == ADD;
        const char *o = add ? "add" : "sub";
        if (nzcv && sz < 4) {
            if (imm) { mov_imm("w9", v); y = "w9"; }
            E("lsl w12, %s, #%d", x, sh); E("%ss w12, w12, %s, lsl #%d", o, y, sh); E("lsr %s, w12, #%d", t, sh);
        } else if (imm) {
            if (arith12(v)) E("%s%s %s, %s, #%u", o, nzcv ? "s" : "", t, x, v);
            else E("%s %s, %s, #%u", add ? "sub" : "add", t, x, -v);
        } else E("%s%s %s, %s, %s", o, nzcv ? "s" : "", t, x, y);
        if (add && (live & FC)) E("cfinv");
        if (live & FP) E("mov w15, %s", t);
        break; }
    case ADC: case SBB:
        if (i.op == ADC) {
            E("cfinv");
            if (sz < 4) { E("lsl w12, %s, #%d", x, sh); E("orr w12, w12, #0x%x", (1u << sh) - 1); E("lsl w11, %s, #%d", y, sh); E("adcs w12, w12, w11"); E("lsr %s, w12, #%d", t, sh); }
            else E("adcs %s, %s, %s", t, x, y);
            if (live & FC) E("cfinv");
        } else if (sz < 4) { E("lsl w12, %s, #%d", x, sh); E("lsl w11, %s, #%d", y, sh); E("sbcs w12, w12, w11"); E("lsr %s, w12, #%d", t, sh); }
        else E("sbcs %s, %s, %s", t, x, y);
        if (sz < 4 && (live & FZ)) { E("clz w11, %s", t); E("lsr w11, w11, #5"); E("rmif x11, #62, #4"); }      // the low bits spoil Z
        if (live & FP) E("mov w15, %s", t);
        break;
    case AND: case OR: case XOR: {
        const char *o = i.op == AND ? "and" : i.op == OR ? "orr" : "eor";
        if (imm) E("%s %s, %s, #0x%x", o, t, x, v); else E("%s %s, %s, %s", o, t, x, y);
        d.put(t);
        flags_result(t, sz, live);
        return; }
    default: break;
    }
    d.put(t);
}

static void shift(const Insn &i, int live) {
    int sz = i.size, bits = 8 * sz;
    const Operand &c = i.o[1];
    bool var = c.k == REG;
    unsigned n = var ? 0 : c.v & 31;
    if (!var && !n) return;                             // changes nothing, flags included
    if (var) E("and w11, w20, #31");
    Rmw d(i.o[0], "w8");
    const char *x = d.v, *t = d.dst("w10");
    if (x == W[4]) { E("mov w8, w23"); x = "w8"; }
    if ((live & FC) && t == x) { E("mov w8, %s", x); x = "w8"; }   // the old value is needed for the carry
    switch (i.op) {
    case SHL:
        if (var) E("lsl %s, %s, w11", t, x); else if (n >= 32) E("mov %s, #0", t); else E("lsl %s, %s, #%u", t, x, n);
        if (sz < 4) E("and w10, w10, #0x%x", (1u << bits) - 1);
        d.put(t);
        flags_result(t, sz, live & ~FO);
        if (live & FC) { if (var) { E("mov w12, #%d", bits); E("sub w12, w12, w11"); E("lsr w12, %s, w12", x); } else E("lsr w12, %s, #%d", x, std::max(0, bits - (int)n)); E("and w12, w12, #1"); set_carry("w12"); }
        return;
    case SHR: case SAR: {
        const char *s = x;
        if (i.op == SAR && sz < 4) { E("sxt%s w8, %s", sz == 1 ? "b" : "h", x); s = "w8"; }
        const char *o = i.op == SAR ? "asr" : "lsr";
        if (var) E("%s %s, %s, w11", o, t, s); else E("%s %s, %s, #%u", o, t, s, n);
        if (i.op == SAR && sz < 4) E("and w10, w10, #0x%x", (1u << bits) - 1);
        d.put(t);
        flags_result(t, sz, live & ~FO);
        if (live & FC) { if (var) { E("sub w12, w11, #1"); E("lsr w12, %s, w12", s); } else E("lsr w12, %s, #%u", s, n - 1); E("and w12, w12, #1"); set_carry("w12"); }
        return; }
    case ROL: case ROR:
        if (sz == 4) {
            if (var) { if (i.op == ROL) { E("neg w12, w11"); E("ror %s, %s, w12", t, x); } else E("ror %s, %s, w11", t, x); }
            else E("ror %s, %s, #%u", t, x, i.op == ROL ? (32 - n) & 31 : n);
        } else {                                        // double the value up, then rotate in 32 bits
            E("orr w8, w8, w8, lsl #%d", bits);
            if (sz == 1) E("orr w8, w8, w8, lsl #16");
            if (var) { if (i.op == ROL) { E("neg w12, w11"); E("ror w10, w8, w12"); } else E("ror w10, w8, w11"); }
            else E("ror w10, w8, #%u", i.op == ROL ? (32 - n) & 31 : n);
            E("and w10, w10, #0x%x", (1u << bits) - 1);
        }
        d.put(t);
        if (live & FC) { if (i.op == ROL) E("and w12, %s, #1", t); else E("ubfx w12, %s, #%d, #1", t, bits - 1); set_carry("w12"); }
        return;
    case RCL: case RCR: {                               // through the carry, by one or a constant
        if (var) { trap(i, "rcl/rcr by cl"); return; }
        E("cset w12, lo");
        E("mov w9, %s", x);
        E("bfi x9, x12, #%d, #1", bits);                // value and carry: bits + 1 wide
        int w = bits + 1, k = n % w;
        int r = i.op == RCR ? k : (w - k) % w;          // rotate right by r
        if (r) { E("lsr x12, x9, #%d", r); E("bfi x12, x9, #%d, #%d", w - r, r); E("mov x9, x12"); }
        if (sz < 4) E("and w10, w9, #0x%x", (1u << bits) - 1); else E("mov %s, w9", t);
        E("ubfx x12, x9, #%d, #1", bits);
        d.put(t);
        if (live & FC) set_carry("w12");
        return; }
    default: break;
    }
}

static void string_op(const Insn &i, int live) {
    static const char *n[5] = {"movs", "cmps", "stos", "lods", "scas"};
    char s[40];
    int z = i.size;
    if (cur_seg) { trap(i, "string segment"); return; }
    if (!i.rep && (i.op == MOVS || i.op == STOS || i.op == LODS)) {
        if (i.op == MOVS) { const char *m = z == 1 ? "b" : z == 2 ? "h" : ""; E("ldr%s w8, [x28, x25]", m); E("str%s w8, [x28, x26]", m); }
        else if (i.op == STOS) store("w19", "[x28, x26]", z);
        else if (z == 4) load("w19", "[x28, x25]", 4);
        else { load("w8", "[x28, x25]", z); put_reg(0, z, "w8"); }
        E("ldr w9, [x29, #%d]", CTX_DF);                // 0 or 1: step = z - 2 z df
        E("mov w10, #%d", z); E("sub w9, w10, w9, lsl #%d", z == 1 ? 1 : z == 2 ? 2 : 3);
        if (i.op != STOS) E("add w25, w25, w9");
        if (i.op != LODS) E("add w26, w26, w9");
        return;
    }
    snprintf(s, sizeof s, "_rt_%s%s%d", i.rep ? i.op == CMPS || i.op == SCAS ? i.rep == 0xf3 ? "repe_" : "repne_" : "rep_" : "", n[i.op - MOVS], z);
    E("bl %s", s);                                      // keep x0-x7 and x15; movs and stos keep NZCV too
}

// ---- x87 instructions
static void fcompare(int a, const char *b, int live) { // ST(0) register a against b into the status word
    if (live) E("mrs x14, nzcv");
    if (!strcmp(b, "#0.0")) E("fcmp d%d, #0.0", a); else E("fcmp d%d, %s", a, b);
    E("mov w8, #0x4000"); E("csel w8, w8, wzr, eq"); E("mov w9, #0x100"); E("csel w8, w9, w8, mi"); E("mov w9, #0x4500"); E("csel w8, w9, w8, vs");
    E("strh w8, [x29, #%d]", CTX_FSW);
    if (live) E("msr nzcv, x14");
}
static void f_arith(int op, int dst, const char *a, const char *b) {   // op as in the modrm: add mul . . sub subr div divr
    static const char *n[8] = {"fadd", "fmul", 0, 0, "fsub", "fsub", "fdiv", "fdiv"};
    if (op & 1 && op > 3) std::swap(a, b);
    E("%s d%d, %s, %s", n[op], dst, a, b);
}
static void fpu(const Insn &i, int live) {
    int r = i.modrm >> 3 & 7, k = i.modrm & 7;
    char d1[8], d2[8];
    if (i.modrm < 0xc0) {
        const Operand &m = i.o[0];
        int e = i.esc;
        if ((e & 1) == 0) {                             // arithmetic with memory: float, int32, double, int16
            int a = fp.st(0);
            string s = mem(m, m.size);
            if (e == 0) { E("ldr s0, %s", s.c_str()); E("fcvt d0, s0"); }
            else if (e == 4) E("ldr d0, %s", s.c_str());
            else if (e == 2) { E("ldr w8, %s", s.c_str()); E("scvtf d0, w8"); }
            else { E("ldrsh w8, %s", s.c_str()); E("scvtf d0, w8"); }
            if (r == 2 || r == 3) { fcompare(a, "d0", live); if (r == 3) fp.pop(); return; }
            snprintf(d1, 8, "d%d", a);
            fp.set(0);
            f_arith(r, a, d1, "d0");
            return;
        }
        string s;
        #define X(e, r) ((e) << 3 | (r))
        switch (X(e, r)) {
        case X(1, 0): s = mem(m, 4); E("ldr s0, %s", s.c_str()); { int d = fp.push(); E("fcvt d%d, s0", d); } return;
        case X(5, 0): s = mem(m, 8); E("ldr d0, %s", s.c_str()); { int d = fp.push(); E("fmov d%d, d0", d); } return;
        case X(1, 2): case X(1, 3): { int a = fp.st(0); s = mem(m, 4); E("fcvt s0, d%d", a); E("str s0, %s", s.c_str()); if (r == 3) fp.pop(); return; }
        case X(5, 2): case X(5, 3): { int a = fp.st(0); s = mem(m, 8); E("str d%d, %s", a, s.c_str()); if (r == 3) fp.pop(); return; }
        case X(3, 0): s = mem(m, 4); E("ldr w8, %s", s.c_str()); { int d = fp.push(); E("scvtf d%d, w8", d); } return;
        case X(7, 0): s = mem(m, 2); E("ldrsh w8, %s", s.c_str()); { int d = fp.push(); E("scvtf d%d, w8", d); } return;
        case X(7, 5): s = mem(m, 8); E("ldr x8, %s", s.c_str()); { int d = fp.push(); E("scvtf d%d, x8", d); } return;
        case X(3, 1): case X(7, 1): case X(5, 1): {     // fisttp
            int a = fp.st(0); E("fcvtzs x8, d%d", a); s = mem(m, m.size);
            if (m.size == 8) E("str x8, %s", s.c_str()); else store("w8", s, m.size);
            fp.pop(); return; }
        case X(3, 2): case X(3, 3): case X(7, 2): case X(7, 3): case X(7, 7): {
            int a = fp.st(0);
            E("fmov d0, d%d", a);
            E("bl _rt_fist%d", 8 * m.size);              // d0 -> x8; uses x9, x10, d1 only
            s = mem(m, m.size);
            if (m.size == 8) E("str x8, %s", s.c_str()); else store("w8", s, m.size);
            if (r != 2) fp.pop();
            return; }
        case X(1, 5): s = mem(m, 2); E("ldrh w8, %s", s.c_str()); E("strh w8, [x29, #%d]", CTX_FCW); return;
        case X(1, 7): s = mem(m, 2); E("ldrh w8, [x29, #%d]", CTX_FCW); E("strh w8, %s", s.c_str()); return;
        case X(5, 7): s = mem(m, 2); E("ldrh w8, [x29, #%d]", CTX_FSW); E("strh w8, %s", s.c_str()); return;
        case X(3, 5): case X(3, 7): case X(1, 4): case X(1, 6): case X(5, 4): case X(5, 6): case X(7, 4): case X(7, 6): {
            const char *h = X(e, r) == X(3, 5) ? "_rt_fld80" : X(e, r) == X(3, 7) ? "_rt_fstp80" : X(e, r) == X(1, 4) ? "_rt_fldenv" : X(e, r) == X(1, 6) ? "_rt_fnstenv" :
                            X(e, r) == X(5, 4) ? "_rt_frstor" : X(e, r) == X(5, 6) ? "_rt_fnsave" : nullptr;
            if (!h) { trap(i, "fbld/fbstp"); return; }
            fp.flush();
            ea(m, "w1");
            helper(h, live);                            // C: (ctx in x29, address w1)
            return; }
        }
        #undef X
        trap(i, "x87 memory form");
        return;
    }
    snprintf(d2, 8, "d%d", 0);
    switch (i.esc) {
    case 0: case 4: case 6: {
        if (i.esc == 6 && r == 3 && k == 1) { int b = fp.st(1); snprintf(d2, 8, "d%d", b); fcompare(fp.st(0), d2, live); fp.pop(); fp.pop(); return; }   // fcompp
        if (r == 2 || r == 3) {
            if (i.esc == 6) break;
            int b = fp.st(k); snprintf(d2, 8, "d%d", b); fcompare(fp.st(0), d2, live); if (r == 3) fp.pop(); return;
        }
        int a = fp.st(0), b = fp.st(k);
        snprintf(d1, 8, "d%d", a); snprintf(d2, 8, "d%d", b);
        if (i.esc == 0) { fp.set(0); f_arith(r, a, d1, d2); }
        else { fp.set(k); f_arith(r > 3 ? r ^ 1 : r, b, d2, d1); }     // DC E0: st(i) = st(0) - st(i); E8: st(i) - st(0)
        if (i.esc == 6) fp.pop();
        return; }
    case 1:
        if (r == 0) { int a = fp.st(k); int d = fp.push(); E("fmov d%d, d%d", d, a); return; }
        if (r == 1) { if (k) fp.swap(k); return; }
        if (i.modrm == 0xd0) return;
        switch (i.modrm) {
        case 0xe0: { int a = fp.st(0); fp.set(0); E("fneg d%d, d%d", a, a); return; }
        case 0xe1: { int a = fp.st(0); fp.set(0); E("fabs d%d, d%d", a, a); return; }
        case 0xe4: fcompare(fp.st(0), "#0.0", live); return;
        case 0xe5: helper("_rt_fxam", live); return;
        case 0xe8: { int d = fp.push(); E("fmov d%d, #1.0", d); return; }
        case 0xee: { int d = fp.push(); E("movi d%d, #0", d); return; }
        case 0xe9: case 0xea: case 0xeb: case 0xec: case 0xed: {
            static const uint64_t c[5] = {0x400a934f0979a371ull, 0x3ff71547652b82feull, 0x400921fb54442d18ull, 0x3fd34413509f79ffull, 0x3fe62e42fefa39efull};
            uint64_t v = c[i.modrm - 0xe9];
            E("movz x8, #%u", (unsigned)(v & 0xffff)); for (int s = 16; s < 64; s += 16) E("movk x8, #%u, lsl #%d", (unsigned)(v >> s & 0xffff), s);
            int d = fp.push(); E("fmov d%d, x8", d); return; }
        case 0xfa: { int a = fp.st(0); fp.set(0); E("fsqrt d%d, d%d", a, a); return; }
        case 0xfc: { int a = fp.st(0); fp.set(0); E("fmov d0, d%d", a); E("bl _rt_frndint"); E("fmov d%d, d0", a); return; }
        case 0xf0: helper("_rt_f2xm1", live); return;
        case 0xf1: helper("_rt_fyl2x", live); return;
        case 0xf2: helper("_rt_fptan", live); return;
        case 0xf3: helper("_rt_fpatan", live); return;
        case 0xf4: helper("_rt_fxtract", live); return;
        case 0xf5: helper("_rt_fprem1", live); return;
        case 0xf8: helper("_rt_fprem", live); return;
        case 0xf9: helper("_rt_fyl2xp1", live); return;
        case 0xfb: helper("_rt_fsincos", live); return;
        case 0xfd: helper("_rt_fscale", live); return;
        case 0xfe: helper("_rt_fsin", live); return;
        case 0xff: helper("_rt_fcos", live); return;
        case 0xf6: fp.flush(); E("sub x27, x27, #8"); return;                  // fdecstp
        case 0xf7: fp.flush(); E("add x27, x27, #8"); return;
        }
        break;
    case 2: case 3:
        if (i.modrm == 0xe9 && i.esc == 2) { int b = fp.st(1); snprintf(d2, 8, "d%d", b); fcompare(fp.st(0), d2, live); fp.pop(); fp.pop(); return; }   // fucompp
        if (i.modrm == 0xe2) { E("strh wzr, [x29, #%d]", CTX_FSW); return; }   // fnclex
        if (i.modrm == 0xe3) { helper("_rt_fninit", live); return; }
        if (r < 4) {                                                          // fcmov
            static const int c[4] = {2, 4, 6, 10};
            int cc = c[r] ^ (i.esc == 3);
            int b = fp.st(k), a = fp.st(0); fp.set(0);
            if (is_par(cc)) break;
            E("fcsel d%d, d%d, d%d, %s", a, b, a, cond(cc));
            return;
        }
        if (i.esc == 3 && (r == 5 || r == 6)) goto comi;
        break;
    case 5:
        if (r == 0) {                                                         // ffree: values stay in place; a run that frees st(n)..st(0) empties the stack
            static uint32_t next, freed;
            if (i.addr != next) freed = 0;
            next = i.addr + i.len; freed |= 1u << k;
            if (k == 0 && freed > 1 && !(freed & (freed + 1))) { for (uint32_t f = freed; f; f >>= 1) fp.pop(); freed = 0; }
            return;
        }
        if (r == 2 || r == 3) { int a = fp.st(0); if (k) { int d = fp.set(k); E("fmov d%d, d%d", d, a); } if (r == 3) fp.pop(); return; }
        if (r == 4 || r == 5) { int b = fp.st(k); snprintf(d2, 8, "d%d", b); fcompare(fp.st(0), d2, live); if (r == 5) fp.pop(); return; }
        break;
    case 7:
        if (i.modrm == 0xe0) { E("ldrh w8, [x29, #%d]", CTX_FSW); E("bfi w19, w8, #0, #16"); return; }
        if (r == 5 || r == 6) goto comi;
        break;
    }
    trap(i, "x87 register form");
    return;
comi: {                                                                        // fcomi: ZF, PF, CF as an unsigned comparison
    int b = fp.st(k), a = fp.st(0);
    E("fcmp d%d, d%d", a, b);
    if (live & FP) { E("cset w15, vc"); }                                      // unordered: 0 (even parity)
    E("cset w8, eq"); E("cset w9, mi"); E("cset w10, vs"); E("orr w8, w8, w10"); E("orr w9, w9, w10");
    E("eor w9, w9, #1"); E("bfi w9, w8, #1, #1"); E("rmif x9, #63, #6");       // Z and C
    if (i.esc == 7) fp.pop();
    return; }
}

// ---- SSE and SSE2. v0-v5 are free here; NZCV only changes in comiss and its like.
// Where a result is one number the rest of the register stays as it is, and a load of one number clears it.
static void not_int(const char *f, int s, const char *w) {     // w8 or the "indefinite" of x86: f = d%d holds the rounded-to-be number, x8 its 64-bit integer
    int l = local_label++;
    E("sxtw x10, w8"); E("eor x10, x10, x8"); E("fcmeq d1, %s%d, %s%d", f, s, f, s); E("fmov x11, d1"); E("orn x10, x10, x11");
    E("cbz x10, Lx%d", l); E("mov w8, #0x80000000"); out += "Lx" + std::to_string(l) + ":\n"; (void)w;
}
static bool simd(const Insn &i, int live) {
    const Operand &m = i.o[0]; bool rg = m.k == REG; int d = 8 + (i.modrm >> 3 & 7), g = i.modrm >> 3 & 7, im_ = i.imm; uint8_t op = i.sop, px = i.pfx;
    bool pd = px == 0x66, ps = px == 0, ss = px == 0xf3, sd = px == 0xf2, one = ss || sd; char c = one ? (ss ? 's' : 'd') : 'q'; const char *T = pd || sd ? "2d" : "4s";
    auto src = [&](char k, int tmp) { if (rg) return 8 + m.reg; int z = k == 'q' ? 16 : k == 'd' ? 8 : k == 's' ? 4 : 2; E("ldr %c%d, %s", k, tmp, mem(m, z).c_str()); return tmp; };
    auto sto = [&](char k, int r) { int z = k == 'q' ? 16 : k == 'd' ? 8 : k == 's' ? 4 : 2; E("str %c%d, %s", k, r, mem(m, z).c_str()); };
    auto part = [&](int from) { E("mov v%d.%c[0], v%d.%c[0]", d, ss ? 's' : 'd', from, ss ? 's' : 'd'); };     // the low number goes into the register
    auto three = [&](const char *n, const char *t) { int s = src('q', 1); E("%s v%d.%s, v%d.%s, v%d.%s", n, d, t, d, t, s, t); return true; };
    if (!op) return false;
    switch (op) {
    case 0x10: case 0x28: case 0x6f: case 0x11: case 0x29: case 0x7f: case 0x2b: case 0xe7: {
        bool to = op == 0x11 || op == 0x29 || op == 0x7f || op == 0x2b || op == 0xe7;
        if ((op == 0x6f || op == 0x7f || op == 0xe7) && (ps || sd)) return false;               // MMX
        if (one && op < 0x12) {
            if (!rg) { if (to) sto(c, d); else E("ldr %c%d, %s", c, d, mem(m, ss ? 4 : 8).c_str()); }
            else if (to) E("mov v%d.%c[0], v%d.%c[0]", 8 + m.reg, c, d, c); else part(8 + m.reg);
            return true;
        }
        if (op == 0x28 || op == 0x29 || op == 0x2b) if (one) return false;
        if (!rg) { if (to) sto('q', d); else E("ldr q%d, %s", d, mem(m, 16).c_str()); }
        else { int s = 8 + m.reg; if (s != d) { if (to) E("mov v%d.16b, v%d.16b", s, d); else E("mov v%d.16b, v%d.16b", d, s); } }
        return true; }
    case 0x12: if (one) return false; if (rg) { if (pd) return false; E("mov v%d.d[0], v%d.d[1]", d, 8 + m.reg); } else { src('d', 1); E("mov v%d.d[0], v1.d[0]", d); } return true;
    case 0x16: if (one) return false; if (rg) { if (pd) return false; E("mov v%d.d[1], v%d.d[0]", d, 8 + m.reg); } else { src('d', 1); E("mov v%d.d[1], v1.d[0]", d); } return true;
    case 0x13: if (one || rg) return false; sto('d', d); return true;
    case 0x17: if (one || rg) return false; E("mov d1, v%d.d[1]", d); sto('d', 1); return true;
    case 0x14: if (one) return false; return three("zip1", T);
    case 0x15: if (one) return false; return three("zip2", T);
    case 0x2a: { if (!one) return false; const char *w = get(Operand(rg ? Decoder::reg(m.reg, 4) : [&] { Operand o = m; o.size = 4; return o; }()), "w8"); E("scvtf %c0, %s", c, w); part(0); return true; }
    case 0x2c: case 0x2d: {
        if (!one) return false; int s = src(c, 0); if (ss) { E("fcvt d0, s%d", s); s = 0; } if (op == 0x2d) { E("frintn d0, d%d", s); s = 0; }
        E("fcvtzs x8, d%d", s); not_int("d", s, "w8"); put_reg(g, 4, "w8"); return true; }
    case 0x2e: case 0x2f: {
        if (one) return false; char k = pd ? 'd' : 's'; int s = src(k, 1); E("fcmp %c%d, %c%d", k, d, k, s);
        if (live & FP) E("cset w15, vc");                                     // as fcomi; S and O are clear
        E("cset w8, eq"); E("cset w9, mi"); E("cset w10, vs"); E("orr w8, w8, w10"); E("orr w9, w9, w10"); E("eor w9, w9, #1"); E("bfi w9, w8, #1, #1"); E("rmif x9, #63, #15");
        return true; }
    case 0x50: if (one || !rg) return false;
        E("fmov x8, d%d", 8 + m.reg); E("mov x9, v%d.d[1]", 8 + m.reg);
        if (pd) { E("lsr x8, x8, #63"); E("lsr x9, x9, #63"); E("orr w8, w8, w9, lsl #1"); }
        else { E("lsr x10, x8, #63"); E("ubfx w8, w8, #31, #1"); E("orr w8, w8, w10, lsl #1"); E("lsr x10, x9, #63"); E("ubfx w9, w9, #31, #1"); E("orr w9, w9, w10, lsl #1"); E("orr w8, w8, w9, lsl #2"); }
        put_reg(g, 4, "w8"); return true;
    case 0x51: { int s = src(c, 1); if (one) { E("fsqrt %c0, %c%d", c, c, s); part(0); } else E("fsqrt v%d.%s, v%d.%s", d, T, s, T); return true; }
    case 0x54: case 0xdb: if (op == 0xdb && !pd) return false; if (one) return false; return three("and", "16b");
    case 0x56: case 0xeb: if (op == 0xeb && !pd) return false; if (one) return false; return three("orr", "16b");
    case 0x57: case 0xef: if (op == 0xef && !pd) return false; if (one) return false; if (rg && 8 + m.reg == d) { E("movi v%d.2d, #0", d); return true; } return three("eor", "16b");
    case 0x55: case 0xdf: { if (op == 0xdf && !pd) return false; if (one) return false; int s = src('q', 1); E("bic v%d.16b, v%d.16b, v%d.16b", d, s, d); return true; }
    case 0x58: case 0x59: case 0x5c: case 0x5e: {
        const char *n = op == 0x58 ? "fadd" : op == 0x59 ? "fmul" : op == 0x5c ? "fsub" : "fdiv";
        if (!one) return three(n, T); int s = src(c, 1); E("%s %c0, %c%d, %c%d", n, c, c, d, c, s); part(0); return true; }
    case 0x5d: case 0x5f: {                                                    // the second one if they are equal or either is no number
        int s = src(c, 1); E("fcmgt v0.%s, v%d.%s, v%d.%s", T, op == 0x5d ? s : d, T, op == 0x5d ? d : s, T); E("bsl v0.16b, v%d.16b, v%d.16b", d, s);
        if (one) part(0); else E("mov v%d.16b, v0.16b", d); return true; }
    case 0x5a: if (one) { int s = src(c, 1); E("fcvt %c0, %c%d", ss ? 'd' : 's', c, s); E("mov v%d.%c[0], v0.%c[0]", d, ss ? 'd' : 's', ss ? 'd' : 's'); }
        else if (ps) { int s = src('d', 1); E("fcvtl v%d.2d, v%d.2s", d, s); } else { int s = src('q', 1); E("fcvtn v%d.2s, v%d.2d", d, s); } return true;
    case 0x5b: { if (sd) return false; int s = src('q', 1); if (ps) { E("scvtf v%d.4s, v%d.4s", d, s); return true; }
        if (pd) { E("frintn v1.4s, v%d.4s", s); s = 1; } E("fcvtzs v0.4s, v%d.4s", s); E("movi v2.4s, #0x4f, lsl #24"); E("fcmgt v2.4s, v2.4s, v%d.4s", s); E("movi v3.4s, #0x80, lsl #24"); E("bsl v2.16b, v0.16b, v3.16b"); E("mov v%d.16b, v2.16b", d); return true; }
    case 0xe6: { if (ps) return false; if (ss) { int s = src('d', 1); E("sxtl v0.2d, v%d.2s", s); E("scvtf v%d.2d, v0.2d", d); return true; }
        int s = src('q', 1); if (sd) { E("frintn v1.2d, v%d.2d", s); s = 1; } E("fcvtzs v0.2d, v%d.2d", s); E("sqxtn v0.2s, v0.2d"); E("mov x8, #0x41e0000000000000"); E("dup v2.2d, x8"); E("fcmgt v2.2d, v2.2d, v%d.2d", s); E("xtn v2.2s, v2.2d");
        E("movi v3.2s, #0x80, lsl #24"); E("bsl v2.8b, v0.8b, v3.8b"); E("fmov d%d, d2", d); return true; }
    case 0xc2: { int s = src(c, 1), q = im_ & 3; if (im_ > 7) return false;
        if (q == 0) E("fcmeq v0.%s, v%d.%s, v%d.%s", T, d, T, s, T); else if (q == 1) E("fcmgt v0.%s, v%d.%s, v%d.%s", T, s, T, d, T); else if (q == 2) E("fcmge v0.%s, v%d.%s, v%d.%s", T, s, T, d, T);
        else { E("fcmeq v0.%s, v%d.%s, v%d.%s", T, d, T, d, T); E("fcmeq v2.%s, v%d.%s, v%d.%s", T, s, T, s, T); E("and v0.16b, v0.16b, v2.16b"); }
        if ((q == 3) != (im_ > 3)) E("mvn v0.16b, v0.16b"); if (one) part(0); else E("mov v%d.16b, v0.16b", d); return true; }
    case 0xc6: { if (one) return false; int s = src('q', 1); if (pd) { E("mov v0.d[0], v%d.d[%d]", d, im_ & 1); E("mov v0.d[1], v%d.d[%d]", s, im_ >> 1 & 1); }
        else for (int k = 0; k < 4; k++) E("mov v0.s[%d], v%d.s[%d]", k, k < 2 ? d : s, im_ >> 2 * k & 3); E("mov v%d.16b, v0.16b", d); return true; }
    case 0x70: { if (ps) return false; int s = src('q', 1); const char *v = "v0"; (void)v;
        if (pd) { if (im_ == (im_ & 3) * 0x55) { E("dup v%d.4s, v%d.s[%d]", d, s, im_ & 3); return true; } for (int k = 0; k < 4; k++) E("mov v0.s[%d], v%d.s[%d]", k, s, im_ >> 2 * k & 3); }
        else { int h = ss ? 4 : 0; E("mov v0.16b, v%d.16b", s); for (int k = 0; k < 4; k++) E("mov v0.h[%d], v%d.h[%d]", h + k, s, h + (im_ >> 2 * k & 3)); }
        E("mov v%d.16b, v0.16b", d); return true; }
    case 0xae: switch (g) {
        case 2: if (rg) return false; E("ldr w8, %s", mem(m, 4).c_str()); E("str w8, [x29, #%d]", CTX_MXCSR); return true;    // rounding other than to nearest is not followed
        case 3: if (rg) return false; E("ldr w8, [x29, #%d]", CTX_MXCSR); E("str w8, %s", mem(m, 4).c_str()); return true;
        case 5: case 6: case 7: return rg; }
        return false;
    }
    if (ss && op == 0x7e) { if (rg) E("fmov d%d, d%d", d, 8 + m.reg); else E("ldr d%d, %s", d, mem(m, 8).c_str()); return true; }
    if (!pd) return false;
    switch (op) {
    case 0x6e: if (rg) E("fmov s%d, %s", d, W[m.reg]); else E("ldr s%d, %s", d, mem(m, 4).c_str()); return true;
    case 0x7e: if (rg) { E("fmov w8, s%d", d); put_reg(m.reg, 4, "w8"); } else sto('s', d); return true;
    case 0xd6: if (rg) E("fmov d%d, d%d", 8 + m.reg, d); else sto('d', d); return true;
    case 0x60: return three("zip1", "16b"); case 0x61: return three("zip1", "8h"); case 0x62: return three("zip1", "4s"); case 0x6c: return three("zip1", "2d");
    case 0x68: return three("zip2", "16b"); case 0x69: return three("zip2", "8h"); case 0x6a: return three("zip2", "4s"); case 0x6d: return three("zip2", "2d");
    case 0x63: case 0x67: case 0x6b: { int s = src('q', 1); const char *n = op == 0x67 ? "sqxtun" : "sqxtn", *a = op == 0x6b ? "4h" : "8b", *b = op == 0x6b ? "8h" : "16b", *f = op == 0x6b ? "4s" : "8h";
        E("%s v0.%s, v%d.%s", n, a, d, f); E("%s2 v0.%s, v%d.%s", n, b, s, f); E("mov v%d.16b, v0.16b", d); return true; }
    case 0x64: return three("cmgt", "16b"); case 0x65: return three("cmgt", "8h"); case 0x66: return three("cmgt", "4s");
    case 0x74: return three("cmeq", "16b"); case 0x75: return three("cmeq", "8h"); case 0x76: return three("cmeq", "4s");
    case 0xfc: return three("add", "16b"); case 0xfd: return three("add", "8h"); case 0xfe: return three("add", "4s"); case 0xd4: return three("add", "2d");
    case 0xf8: return three("sub", "16b"); case 0xf9: return three("sub", "8h"); case 0xfa: return three("sub", "4s"); case 0xfb: return three("sub", "2d");
    case 0xdc: return three("uqadd", "16b"); case 0xdd: return three("uqadd", "8h"); case 0xec: return three("sqadd", "16b"); case 0xed: return three("sqadd", "8h");
    case 0xd8: return three("uqsub", "16b"); case 0xd9: return three("uqsub", "8h"); case 0xe8: return three("sqsub", "16b"); case 0xe9: return three("sqsub", "8h");
    case 0xda: return three("umin", "16b"); case 0xde: return three("umax", "16b"); case 0xea: return three("smin", "8h"); case 0xee: return three("smax", "8h");
    case 0xe0: return three("urhadd", "16b"); case 0xe3: return three("urhadd", "8h"); case 0xd5: return three("mul", "8h");
    case 0xe4: case 0xe5: case 0xf5: { int s = src('q', 1); char u = op == 0xe4 ? 'u' : 's'; E("%cmull v0.4s, v%d.4h, v%d.4h", u, d, s); E("%cmull2 v2.4s, v%d.8h, v%d.8h", u, d, s); E("%s v%d.%s, v0.%s, v2.%s", op == 0xf5 ? "addp" : "uzp2", d, op == 0xf5 ? "4s" : "8h", op == 0xf5 ? "4s" : "8h", op == 0xf5 ? "4s" : "8h"); return true; }
    case 0xf4: { int s = src('q', 1); E("xtn v0.2s, v%d.2d", d); E("xtn v2.2s, v%d.2d", s); E("umull v%d.2d, v0.2s, v2.2s", d); return true; }
    case 0xf6: { int s = src('q', 1); E("uabd v0.16b, v%d.16b, v%d.16b", d, s); E("uaddlp v0.8h, v0.16b"); E("uaddlp v0.4s, v0.8h"); E("uaddlp v%d.2d, v0.4s", d); return true; }
    case 0xd7: if (!rg) return false; E("mov x8, #0x0201"); E("movk x8, #0x0804, lsl #16"); E("movk x8, #0x2010, lsl #32"); E("movk x8, #0x8040, lsl #48"); E("dup v1.2d, x8"); E("sshr v0.16b, v%d.16b, #7", 8 + m.reg); E("and v0.16b, v0.16b, v1.16b");
        E("ext v1.16b, v0.16b, v0.16b, #8"); E("zip1 v0.16b, v0.16b, v1.16b"); E("addv h0, v0.8h"); E("fmov w8, s0"); put_reg(g, 4, "w8"); return true;
    case 0xc4: if (rg) E("mov v%d.h[%d], %s", d, im_ & 7, W[m.reg]); else { Operand o = m; o.size = 2; E("mov v%d.h[%d], %s", d, im_ & 7, get(o, "w8")); } return true;
    case 0xc5: if (!rg) return false; E("umov w8, v%d.h[%d]", 8 + m.reg, im_ & 7); put_reg(g, 4, "w8"); return true;
    case 0x71: case 0x72: case 0x73: { if (!rg) return false; int s = 8 + m.reg, bits = op == 0x71 ? 16 : op == 0x72 ? 32 : 64, n = im_; const char *t = bits == 16 ? "8h" : bits == 32 ? "4s" : "2d"; if (!n) return true;
        if (op == 0x73 && (g == 3 || g == 7)) { if (n > 15) { E("movi v%d.2d, #0", s); return true; } E("movi v0.2d, #0"); if (g == 3) E("ext v%d.16b, v%d.16b, v0.16b, #%d", s, s, n); else E("ext v%d.16b, v0.16b, v%d.16b, #%d", s, s, 16 - n); return true; }
        if (g == 4 && op != 0x73) { E("sshr v%d.%s, v%d.%s, #%d", s, t, s, t, std::min(n, bits - 1)); return true; }
        if (g != 2 && g != 6) return false; if (n >= bits) { E("movi v%d.2d, #0", s); return true; }
        E("%s v%d.%s, v%d.%s, #%d", g == 2 ? "ushr" : "shl", s, t, s, t, n); return true; }
    case 0xd1: case 0xd2: case 0xd3: case 0xe1: case 0xe2: case 0xf1: case 0xf2: case 0xf3: {
        int s = src('q', 1), bits = (op & 3) == 1 ? 16 : (op & 3) == 2 ? 32 : 64, l = local_label++; const char *t = bits == 16 ? "8h" : bits == 32 ? "4s" : "2d"; bool ar = op >> 4 == 0xe;
        E("fmov x8, d%d", s); E("lsr x9, x8, #%d", bits == 16 ? 4 : bits == 32 ? 5 : 6); E("cbz x9, Lx%d", l); E("mov x8, #%d", ar ? bits - 1 : bits); out += "Lx" + std::to_string(l) + ":\n";
        if (op < 0xf0) E("neg x8, x8"); E("dup v0.%s, %s", t, bits == 64 ? "x8" : "w8"); E("%s v%d.%s, v%d.%s, v0.%s", ar ? "sshl" : "ushl", d, t, d, t, t); return true; }
    }
    return false;
}

static void bit_op(const Insn &i, int live) {
    const Operand &o = i.o[0], &n = i.o[1];
    int bits = 8 * o.size;
    if (o.size == 2 && o.k == MEM && n.k == REG) { trap(i, "bt m16, r16"); return; }
    string m; const char *x;
    if (o.k == MEM) {
        ea(o, "w14");
        if (n.k == REG) { E("asr w8, %s, #5", get(n, "w9")); E("add w14, w14, w8, lsl #2"); }
        m = "[x28, x14]";
        load("w8", m, o.size); x = "w8";
    } else x = get(o, "w8");
    if (n.k == IMM) E("mov w9, #%u", n.v & (bits - 1)); else E("and w9, %s, #%d", W[n.reg], bits - 1);
    E("lsr w12, %s, w9", x);
    if (i.op != BT) {
        E("mov w10, #1"); E("lsl w10, w10, w9");
        E("%s w10, %s, w10", i.op == BTS ? "orr" : i.op == BTR ? "bic" : "eor", x);
        if (o.k == MEM) store("w10", m, o.size); else put_reg(o.reg, o.size, "w10");
    }
    if (live & FC) { E("and w12, w12, #1"); set_carry("w12"); }
}

static void insn(const Insn &i, int live) {
    cur_seg = i.seg;
    const Operand &a = i.o[0], &b = i.o[1];
    switch (i.op) {
    case ADD: case OR: case ADC: case SBB: case AND: case SUB: case XOR: case CMP: case TEST: alu(i, live); return;
    case MOV:
        if (a.k == REG && b.k == IMM && a.size == 4 && a.reg != 4) { mov_imm(W[a.reg], b.v); return; }
        if (a.k == REG && b.k == MEM && a.size == 4 && a.reg != 4) { load(W[a.reg], mem(b, 4), 4); return; }
        if (a.k == REG && b.k == REG && a.size == 4 && a.reg != 4) { if (a.reg != b.reg) E("mov %s, %s", W[a.reg], W[b.reg]); return; }
        if (a.k == MEM && b.k == IMM && !(b.v & (a.size == 4 ? ~0u : (1u << 8 * a.size) - 1))) { store("wzr", mem(a, a.size), a.size); return; }
        if (a.k == MEM && b.k == REG && (a.size == 2 || (a.size == 1 && b.reg < 4))) { store(W[b.reg], mem(a, a.size), a.size); return; }
        { const char *v = get(b, "w8"); put(a, v); }
        return;
    case MOVZX: { const char *d = a.size == 4 && a.reg != 4 ? W[a.reg] : "w8"; const char *v = get(b, d); put_reg(a.reg, a.size, v); return; }
    case MOVSX: {
        const char *d = a.size == 4 && a.reg != 4 ? W[a.reg] : "w8";
        if (b.k == MEM) E("ldrs%s %s, %s", b.size == 1 ? "b" : "h", d, mem(b, b.size).c_str());
        else if (b.size == 1 && b.reg >= 4) E("sbfx %s, %s, #8, #8", d, W[b.reg - 4]);
        else E("sxt%s %s, %s", b.size == 1 ? "b" : "h", d, W[b.reg]);
        put_reg(a.reg, a.size, d); return; }
    case LEA:
        cur_seg = 0;
        if (a.reg == 4 && a.size == 4) {
            if (b.reg == 4 && b.index < 0 && (arith12(b.v) || arith12(-b.v))) { if (arith12(b.v)) E("add x23, x23, #%u", b.v); else E("sub x23, x23, #%u", -b.v); return; }
            ea(b, "w16"); set_esp("w16"); return;
        }
        if (a.size == 4 && b.index != a.reg) { ea(b, W[a.reg]); return; }
        ea(b, "w16"); put_reg(a.reg, a.size, "w16"); return;
    case XCHG: {
        const char *v = get(b, "w9");
        if (v != string("w9")) E("mov w9, %s", v);
        Rmw d(a, "w8");
        if (d.v != string("w8")) E("mov w8, %s", d.v);
        d.put("w9"); put_reg(b.reg, b.size, "w8"); return; }
    case INC: case DEC: {
        int sz = i.o[0].size, sh = 32 - 8 * sz;
        bool nz = live & (FZ | FS | FO);
        const char *o = i.op == INC ? "add" : "sub";
        if (a.k == REG && a.reg == 4 && sz == 4) { E("%s x23, x23, #1", o); return; }
        Rmw d(a, "w8");
        const char *t = d.dst("w10");
        if (!nz) E("%s %s, %s, #1", o, t, d.v);
        else {
            if (live & FC) E("cset w11, hs");
            if (sz == 4) E("%ss %s, %s, #1", o, t, d.v);
            else { E("lsl w12, %s, #%d", d.v, sh); E("mov w9, #1"); E("%ss w12, w12, w9, lsl #%d", o, sh); E("lsr w10, w12, #%d", sh); }
            if (live & FC) E("rmif x11, #63, #2");
        }
        if (live & FP) E("mov w15, %s", t);
        d.put(t); return; }
    case NOT: { Rmw d(a, "w8"); const char *t = d.dst("w10"); E("mvn %s, %s", t, d.v); d.put(t); return; }
    case NEG: {
        int sz = a.size, sh = 32 - 8 * sz;
        Rmw d(a, "w8");
        const char *t = d.dst("w10");
        if (!live) E("neg %s, %s", t, d.v);
        else if (sz == 4) E("negs %s, %s", t, d.v);
        else { E("negs w12, %s, lsl #%d", d.v, sh); E("lsr w10, w12, #%d", sh); }
        if (live & FP) E("mov w15, %s", t);
        d.put(t); return; }
    case MUL: case IMUL1: {
        int sz = a.size;
        bool s = i.op == IMUL1;
        const char *v = get(a, "w8");
        if (sz == 4) {
            E("%s x9, w19, %s", s ? "smull" : "umull", v);
            E("mov w19, w9"); E("lsr x21, x9, #32");
            if (live & (FC | FO)) { if (s) E("cmp x9, w9, sxtw"); else E("cmp x21, #0"); }
        } else {
            const char *x = sz == 1 ? "b" : "h";
            E("%s w9, w19", ((s ? "sxt" : "uxt") + string(x)).c_str());
            if (s) { E("sxt%s w8, %s", x, v); v = "w8"; }
            E("mul w9, w9, %s", v);
            if (sz == 1) E("bfi w19, w9, #0, #16"); else { E("bfi w19, w9, #0, #16"); E("lsr w10, w9, #16"); E("bfi w21, w10, #0, #16"); }
            if (live & (FC | FO)) { if (s) E("cmp w9, w9, sxt%s", x); else E("cmp wzr, w9, lsr #%d", 8 * sz); }
        }
        if (live & (FC | FO)) { E("cset w12, eq"); E("rmif x12, #63, #2"); E("eor w12, w12, #1"); E("rmif x12, #0, #1"); }
        return; }
    case IMUL: {
        const Operand &c = i.o[2];
        int sz = a.size;
        const char *x, *y;
        if (c.k == NONE) { y = get(b, "w9"); x = get(a, "w8"); }
        else { x = get(b, "w8"); mov_imm("w9", c.v); y = "w9"; }
        if (sz == 4 && !(live & (FC | FO)) && a.reg != 4) { E("mul %s, %s, %s", W[a.reg], x, y); return; }
        if (sz == 2) { E("sxth w8, %s", x); E("sxth w9, %s", y); E("smull x9, w8, w9"); if (live & (FC | FO)) E("cmp x9, w9, sxth"); }
        else { E("smull x9, %s, %s", x, y); if (live & (FC | FO)) E("cmp x9, w9, sxtw"); }
        put_reg(a.reg, sz, "w9");
        if (live & (FC | FO)) { E("cset w12, eq"); E("rmif x12, #63, #2"); E("eor w12, w12, #1"); E("rmif x12, #0, #1"); }
        return; }
    case DIV: case IDIV: {
        int sz = a.size;
        bool s = i.op == IDIV;
        const char *v = get(a, "w8");
        int l = local_label++;
        E("cbnz %s, Lx%d", v, l); E("mov w17, #%u", i.addr & 0xffff); E("movk w17, #%u, lsl #16", i.addr >> 16); E("bl _rt_div0"); out += "Lx" + std::to_string(l) + ":\n";
        if (sz == 4) {
            E("orr x9, x19, x21, lsl #32");
            if (s) E("sxtw x8, %s", v); else E("mov w8, %s", v);
            E("%cdiv x10, x9, x8", s ? 's' : 'u'); E("msub x11, x10, x8, x9"); E("mov w19, w10"); E("mov w21, w11");
        } else if (sz == 2) {
            E("and w9, w19, #0xffff"); E("bfi w9, w21, #16, #16"); if (s) { E("sxth w8, %s", v); v = "w8"; }
            E("%cdiv w10, w9, %s", s ? 's' : 'u', v); E("msub w11, w10, %s, w9", v); E("bfi w19, w10, #0, #16"); E("bfi w21, w11, #0, #16");
        } else {
            E("%s w9, w19", s ? "sxth" : "uxth"); if (s) { E("sxtb w8, %s", v); v = "w8"; }
            E("%cdiv w10, w9, %s", s ? 's' : 'u', v); E("msub w11, w10, %s, w9", v); E("bfi w19, w10, #0, #8"); E("bfi w19, w11, #8, #8");
        }
        return; }
    case ROL: case ROR: case RCL: case RCR: case SHL: case SHR: case SAR: shift(i, live); return;
    case SHLD: case SHRD: {
        if (a.size != 4) { trap(i, "shld r16"); return; }
        const char *y = W[b.reg];
        bool left = i.op == SHLD;
        if (i.o[2].k == IMM && !i.o[2].v) return;
        Rmw d(a, "w8");
        const char *t = d.dst("w10");
        const char *x = d.v;
        if (live & FC) { E("mov w11, %s", x); }
        if (i.o[2].k == IMM) {
            unsigned n = i.o[2].v;
            if (left) E("extr %s, %s, %s, #%u", t, x, y, 32 - n); else E("extr %s, %s, %s, #%u", t, y, x, n);
            d.put(t); flags_result(t, 4, live & ~FO);
            if (live & FC) { E("ubfx w12, w11, #%u, #1", left ? 32 - n : n - 1); set_carry("w12"); }
        } else {
            if (left) { E("mov w9, %s", y); E("orr x9, x9, %s, lsl #32", string("x" + string(x + 1)).c_str()); E("and w12, w20, #31"); E("lsl x9, x9, x12"); E("lsr x9, x9, #32"); }
            else { E("mov w9, %s", x); E("orr x9, x9, x%s, lsl #32", y + 1); E("and w12, w20, #31"); E("lsr x9, x9, x12"); }
            E("mov %s, w9", t); d.put(t); flags_result(t, 4, live);
            if (live & FC) { if (left) E("neg w12, w12"); else E("sub w12, w12, #1"); E("lsr w12, w11, w12"); E("and w12, w12, #1"); set_carry("w12"); }
        }
        return; }
    case PUSH: {
        if (a.size == 2) { const char *v = get(a, "w8"); E("strh %s, [x23, #-2]!", v); return; }
        const char *v;
        if (a.k == IMM && !a.v) v = "wzr"; else v = get(a, "w8");
        if (v == W[4]) { E("mov w8, w23"); v = "w8"; }
        push_w(v); return; }
    case POP:
        if (a.size == 2) { E("ldrh w8, [x23], #2"); put(a, "w8"); return; }
        if (a.k == REG && a.reg != 4) { E("ldr %s, [x23], #4", W[a.reg]); return; }
        E("ldr w8, [x23], #4"); put(a, "w8"); return;
    case PUSHA: E("mov w8, w23"); for (int r = 0; r < 8; r++) push_w(r == 4 ? "w8" : W[r]); return;
    case POPA: for (int r = 7; r >= 0; r--) if (r == 4) E("add x23, x23, #4"); else E("ldr %s, [x23], #4", W[r]); return;
    case PUSHF: case LAHF:
        E("cset w8, lo"); parity(); E("eor w13, w13, #1"); E("bfi w8, w13, #2, #1");
        E("cset w13, eq"); E("bfi w8, w13, #6, #1"); E("cset w13, mi"); E("bfi w8, w13, #7, #1"); E("orr w8, w8, #2");
        if (i.op == LAHF) { E("bfi w19, w8, #8, #8"); return; }
        E("cset w13, vs"); E("bfi w8, w13, #11, #1"); E("ldr w13, [x29, #%d]", CTX_DF); E("bfi w8, w13, #10, #1"); E("orr w8, w8, #0x200");
        push_w("w8"); return;
    case POPF: case SAHF:
        if (i.op == SAHF) E("ubfx w8, w19, #8, #8"); else { E("ldr w8, [x23], #4"); E("ubfx w9, w8, #10, #1"); E("str w9, [x29, #%d]", CTX_DF); }
        if (live & (FC | FZ | FS | FO)) {
            E("eor w9, w8, #1"); E("rmif x9, #63, #2");                        // C
            E("rmif x8, #4, #4"); E("rmif x8, #4, #8");                        // Z: bit 6, S: bit 7
            if (i.op == POPF) E("rmif x8, #11, #1");
        }
        if (live & FP) { E("ubfx w15, w8, #2, #1"); E("eor w15, w15, #1"); }
        return;
    case CWDE: if (i.size == 4) E("sxth w19, w19"); else { E("sxtb w8, w19"); E("bfi w19, w8, #0, #16"); } return;
    case CDQ: if (i.size == 4) E("asr w21, w19, #31"); else { E("sbfx w8, w19, #15, #1"); E("bfi w21, w8, #0, #16"); } return;
    case NOP: return;
    case SETCC:
        if (is_par(i.cc)) { parity(); if (i.cc == 10) E("mvn w13, w13"); E("and w8, w13, #1"); } else E("cset w8, %s", cond(i.cc));
        put(a, "w8"); return;
    case CMOV: {
        const char *v = get(b, "w9"), *d = get(a, "w8");
        if (is_par(i.cc)) { trap(i, "cmovp"); return; }
        E("csel w8, %s, %s, %s", v, d, cond(i.cc)); put_reg(a.reg, a.size, "w8"); return; }
    case LEAVE: E("add x23, x28, x24"); E("ldr w24, [x23], #4"); return;
    case ENTER: push_w("w24"); E("mov w24, w23"); if (a.v) add_imm("w8", "w23", -a.v), set_esp("w8"); return;
    case XLAT: E("add w16, w22, w19, uxtb"); E("ldrb w8, [x28, x16]"); E("bfi w19, w8, #0, #8"); return;
    case BSWAP: E("rev %s, %s", W[a.reg], W[a.reg]); return;
    case BT: case BTS: case BTR: case BTC: bit_op(i, live); return;
    case BSF: case BSR: {
        if (a.size != 4) { trap(i, "bsf r16"); return; }
        const char *v = get(b, "w8");
        if (v != string("w8")) E("mov w8, %s", v);
        if (i.op == BSF) { E("rbit w9, w8"); E("clz w9, w9"); } else { E("clz w9, w8"); E("eor w9, w9, #31"); }
        int l = local_label++;
        E("cbz w8, Lx%d", l); put_reg(a.reg, 4, "w9"); out += "Lx" + std::to_string(l) + ":\n";
        if (live) E("cmp w8, #0");
        return; }
    case XADD: {
        const char *v = get(b, "w9");
        if (v != string("w9")) E("mov w9, %s", v);
        Rmw d(a, "w8");
        if (d.v != string("w8")) E("mov w8, %s", d.v);
        if (a.size == 4) E("adds w10, w8, w9"); else { E("lsl w12, w8, #%d", 32 - 8 * a.size); E("adds w12, w12, w9, lsl #%d", 32 - 8 * a.size); E("lsr w10, w12, #%d", 32 - 8 * a.size); }
        if (live & FC) E("cfinv");
        if (live & FP) E("mov w15, w10");
        put_reg(b.reg, b.size, "w8"); d.put("w10"); return; }
    case CMPXCHG: {
        if (a.size != 4) { trap(i, "cmpxchg r8/r16"); return; }
        Rmw d(a, "w8");
        if (d.v != string("w8")) E("mov w8, %s", d.v);
        if (live & FP) E("sub w15, w19, w8"); E("cmp w19, w8"); E("csel w9, %s, w8, eq", W[b.reg]); d.put("w9"); E("mov w19, w8"); return; }
    case CMPXCHG8B: trap(i, "cmpxchg8b"); return;
    case MOVS: case CMPS: case STOS: case LODS: case SCAS: string_op(i, live); return;
    case CLC: E("mov w8, #1"); E("rmif x8, #63, #2"); return;
    case STC: E("rmif xzr, #63, #2"); return;
    case CMC: E("cfinv"); return;
    case CLD: E("str wzr, [x29, #%d]", CTX_DF); return;
    case STD: E("mov w8, #1"); E("str w8, [x29, #%d]", CTX_DF); return;
    case RDTSC: E("mrs x8, cntvct_el0"); E("mov w9, #42"); E("mul x8, x8, x9"); E("mov w19, w8"); E("lsr x21, x8, #32"); return;     // about 1 GHz
    case CPUID: mov_imm("w17", i.addr); helper("_rt_cpuid", live); return;
    case FPU: fpu(i, live); return;
    case INT3: trap(i, "int3"); return;
    case INT: trap(i, "int"); return;
    case SIMD: if (!simd(i, live)) trap(i, "mmx/sse"); return;
    case BAD: trap(i, "data or unknown"); return;
    default: trap(i, "unhandled"); return;
    }
}

static bool comments;
static std::map<uint32_t, string> hooks;               // address -> name

static void block(const Block &b, bool falls) {
    // flags needed after each instruction
    vector<Insn> v; vector<uint8_t> live;
    for (uint32_t p = b.a; p < b.end;) { Insn i; decode(p, i); v.push_back(i); p += std::max<int>(i.len, 1); }
    live.resize(v.size());
    int l = b.out;
    for (size_t k = v.size(); k--;) { live[k] = l; l = (l & ~fl_def(v[k])) | fl_use(v[k]); }
    fp.reset();
    for (size_t k = 0; k < v.size(); k++) {
        const Insn &i = v[k];
        if (comments) { char t[64]; snprintf(t, sizeof t, "// %08x op %d live %d\n", i.addr, i.op, live[k]); out += t; }
        cur_seg = i.seg;
        switch (i.op) {
        case CALL: {
            fp.flush();
            uint32_t t = i.o[0].v;
            bool known = block_at(t) >= 0;
            if (!known) mov_imm("w17", t);
            call_seq(i.next());
            if (known) { if (!near_(t)) externs.insert(t); E("bl f_%08x", t); } else E("bl _rt_icall");
            break; }
        case CALLI: {
            fp.flush();
            const char *t = get(i.o[0], "w8");
            E("mov w17, %s", t);
            call_seq(i.next()); E("bl _rt_icall");
            break; }
        case RET:
            fp.flush();
            E("ldp x30, x9, [sp], #16"); E("sub x9, x9, x23"); E("mov w10, #%u", i.o[0].v); E("cbnz x9, Lfar%d", chunk_no); E("add x23, x23, #%u", 4 + (i.o[0].v < 4000 ? i.o[0].v : 0));
            if (i.o[0].v >= 4000) E("add x23, x23, x10");
            E("ret");
            break;
        case JMP: fp.flush(); jump(i.o[0].v); break;
        case JMPI: { fp.flush(); const char *t = get(i.o[0], "w8"); E("mov w17, %s", t); E("b _rt_ijmp"); break; }
        case JCC: case LOOP: case LOOPE: case LOOPNE: case JECXZ: fp.flush(); branch(i); break;
        default: insn(i, live[k]);
        }
    }
    fp.flush();
    const Insn &last = v.back();
    if (!last.ends() && !falls) jump(last.next());
}

int main(int argc, char **argv) {
    if (argc < 6) die("usage: x86a64 <file> <name> <base|0> <out prefix> <parts> [--seed addr] [--hook name|addr] [--comments]");
    string name = argv[2], prefix = argv[4];
    int parts = atoi(argv[5]);
    vector<uint32_t> seeds;
    im.load(argv[1], strtoul(argv[3], 0, 16));
    for (int k = 6; k < argc; k++) {
        string o = argv[k];
        if (o == "--comments") comments = true;
        else if (o == "--seed") seeds.push_back(strtoul(argv[++k], 0, 16));
        else if (o == "--hook") {
            string h = argv[++k];
            uint32_t a = im.exports.count(h) ? im.exports[h] : h.compare(0, 2, "0x") ? 0 : strtoul(h.c_str(), 0, 16);
            if (!a) die("no function %s in %s", h.c_str(), argv[1]);
            hooks[a] = h; seeds.push_back(a);
        } else die("what is %s?", argv[k]);
    }
    find_code(seeds);
    make_blocks();
    uint32_t total = 0; int entries = 0;
    for (auto &b : blocks) { total += b.end - b.a; entries += (mk(b.a) & ENTRY) != 0; }
    // parts: runs of chunks small enough for conditional branches (1 MB); one label file scope each
    const uint32_t CHUNK = 40000;
    vector<string> text;
    vector<std::pair<uint32_t, uint32_t>> chunks;
    for (size_t k = 0; k < blocks.size();) {
        size_t j = k;
        while (j < blocks.size() && blocks[j].a - blocks[k].a < CHUNK) j++;
        chunks.push_back({(uint32_t)k, (uint32_t)j}); k = j;
    }
    for (auto &c : chunks) {
        out.clear();
        out = "Lfar" + std::to_string(++chunk_no) + ":\tb _rt_ret_far\n";
        chunk_lo = blocks[c.first].a; chunk_hi = blocks[c.second - 1].a + 1;
        for (uint32_t k = c.first; k < c.second; k++) {
            const Block &b = blocks[k];
            bool prev = k > c.first && blocks[k - 1].end == b.a;
            char t[96];
            if (mk(b.a) & ENTRY) {
                if (prev) { Insn i; uint32_t p = blocks[k - 1].a, q = p; while (p < blocks[k - 1].end) { q = p; decode(p, i); p += std::max<int>(i.len, 1); } (void)q; if (!i.ends()) { snprintf(t, sizeof t, "\tb L_%08x\n", b.a); out += t; } }
                snprintf(t, sizeof t, "f_%08x:\tstp x30, x23, [sp, #-16]!\n", b.a); out += t;
            }
            snprintf(t, sizeof t, "L_%08x:\n", b.a); out += t;
            auto h = hooks.find(b.a);
            if (h != hooks.end()) { mov_imm("w17", b.a); E("b _rt_hook"); continue; }
            bool falls = k + 1 < c.second && blocks[k + 1].a == b.end;
            block(b, falls);
        }
        text.push_back(out);
    }
    size_t bytes = 0, done = 0; for (auto &t : text) bytes += t.size();
    size_t n = 0;
    for (int p = 0; p < parts; p++) {
        string path = prefix + "_" + std::to_string(p) + ".s";
        FILE *f = fopen(path.c_str(), "w");
        if (!f) die("cannot write %s", path.c_str());
        fprintf(f, "\t.section __TEXT,__text,regular,pure_instructions\n\t.build_version macos, 15, 0\n\t.p2align 2\n");
        size_t want = bytes * (p + 1) / parts;
        for (; n < text.size() && (done < want || p == parts - 1); n++) {
            // names seen by other parts carry the module's name; within the text they are set as aliases
            for (uint32_t k = chunks[n].first; k < chunks[n].second; k++) {
                uint32_t a = blocks[k].a;
                bool e = mk(a) & ENTRY, x = externs.count(a);
                if (e || x) fprintf(f, "\t.private_extern %s_f_%08x\n\t.globl %s_f_%08x\n\t.private_extern %s_L_%08x\n\t.globl %s_L_%08x\n", name.c_str(), a, name.c_str(), a, name.c_str(), a, name.c_str(), a);
            }
            // rewrite f_xxxxxxxx and L_xxxxxxxx to the full names where they are visible or defined elsewhere
            const string &t = text[n];
            uint32_t lo = blocks[chunks[n].first].a, hi = blocks[chunks[n].second - 1].a;
            string r; r.reserve(t.size() + t.size() / 8);
            for (size_t q = 0; q < t.size();) {
                char c = t[q];
                if ((c == 'f' || c == 'L') && t[q + 1] == '_' && (q == 0 || t[q - 1] == '\n' || t[q - 1] == ' ')) {
                    uint32_t a = strtoul(t.substr(q + 2, 8).c_str(), 0, 16);
                    if (a < lo || a > hi || (mk(a) & ENTRY) || externs.count(a)) { r += name; r += '_'; }
                    r.append(t, q, 10); q += 10;
                } else { r += c; q++; }
            }
            fwrite(r.data(), 1, r.size(), f);
            done += t.size();
        }
        fclose(f);
    }
    // the table: guest address, host code; sorted
    FILE *f = fopen((prefix + "_table.s").c_str(), "w");
    if (!f) die("cannot write the table");
    fprintf(f, "\t.build_version macos, 15, 0\n\t.section __DATA_CONST,__const\n\t.p2align 3\n\t.private_extern _%s_table\n\t.globl _%s_table\n_%s_table:\n\t.quad %d, 0x%x\n", name.c_str(), name.c_str(), name.c_str(), entries, im.base);
    for (auto &b : blocks) if (mk(b.a) & ENTRY) fprintf(f, "\t.quad 0x%x, %s_f_%08x\n", b.a, name.c_str(), b.a);
    fclose(f);
    if (!xuse.empty()) fprintf(stderr, "%s: %zu calls and returns pass flags\n", name.c_str(), xuse.size());
    fprintf(stderr, "%s: base %08x, %zu blocks, %d entries, %d jump tables, %u of %u code bytes;", name.c_str(), im.base, blocks.size(), entries, ntables, total, im.hi - im.lo);
    for (auto &t : traps) fprintf(stderr, " %s:%d", t.first.c_str(), t.second);
    fprintf(stderr, "\n");
}
