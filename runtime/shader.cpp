// SPDX-License-Identifier: GPL-3.0-or-later
// Direct3D 9 shaders (vs 1.1-3.0, ps 1.1-3.0) and the fixed-function pipeline as Metal shading language.
// Buffers: 0 constants c[], 1 uniforms, 2 fixed-function uniforms; vertex data from 8 on. The vertex data arrives through [[stage_in]].
#include "shader.h"
#include <cstdarg>
#include <cstdio>
using std::string;

enum { NOP, MOV, ADD, SUB, MAD, MUL, RCP, RSQ, DP3, DP4, MIN, MAX, SLT, SGE, EXP, LOG, LIT, DST, LRP, FRC, M4x4, M4x3, M3x4, M3x3, M3x2, CALL, CALLNZ, LOOP, RET, ENDLOOP, LABEL, DCL, POW, CRS, SGN, ABS, NRM, SINCOS, REP, ENDREP, IF, IFC, ELSE, ENDIF, BREAK, BREAKC, MOVA, DEFB, DEFI,
    TEXCOORD = 64, TEXKILL, TEX, TEXBEM, TEXBEML, TEXREG2AR, TEXREG2GB, TEXM3x2PAD, TEXM3x2TEX, TEXM3x3PAD, TEXM3x3TEX, TEXM3x3DIFF, TEXM3x3SPEC, TEXM3x3VSPEC, EXPP, LOGP, CND, DEF, TEXREG2RGB, TEXDP3TEX, TEXM3x2DEPTH, TEXDP3, TEXM3x3, TEXDEPTH, CMP, BEM, DP2ADD, DSX, DSY, TEXLDD, SETP, TEXLDL, BREAKP };
enum { R_TEMP, R_INPUT, R_CONST, R_ADDR, R_RAST, R_ATTR, R_TEXOUT, R_CONSTI, R_COLOR, R_DEPTH, R_SAMPLER, R_CONST2, R_CONST3, R_CONST4, R_BOOL, R_LOOP, R_HALF, R_MISC, R_LABEL, R_PRED };

static int args1(unsigned op, int minor) {                 // words after a version 1 instruction
    switch (op) {
    case NOP: case RET: case 0xfffd: return 0;
    case TEXKILL: return 1;
    case TEXCOORD: case TEX: return minor == 4 ? 2 : 1;
    case MOV: case RCP: case RSQ: case EXP: case LOG: case LIT: case FRC: case EXPP: case LOGP: case DCL: case TEXDP3: case MOVA:
    case TEXBEM: case TEXBEML: case TEXREG2AR: case TEXREG2GB: case TEXREG2RGB: case TEXM3x2PAD: case TEXM3x2TEX: case TEXM3x3PAD: case TEXM3x3TEX: case TEXM3x3VSPEC: case TEXM3x3: case TEXDP3TEX: case TEXM3x2DEPTH: return 2;
    case TEXDEPTH: return 1;
    case ADD: case SUB: case MUL: case DP3: case DP4: case MIN: case MAX: case SLT: case SGE: case DST: case M4x4: case M4x3: case M3x4: case M3x3: case M3x2: case TEXM3x3SPEC: case BEM: return 3;
    case MAD: case LRP: case CND: case CMP: return 4;
    case DEF: return 5;
    }
    return 0;
}
static int length(uint32_t t, int major, int minor) {
    unsigned op = t & 0xffff;
    if (op == 0xfffe) return t >> 16 & 0x7fff;
    return major >= 2 ? t >> 24 & 15 : args1(op, minor);
}
static int rtype(uint32_t t) { return (t >> 28 & 7) | (t >> 8 & 0x18); }

// A value that goes from the vertex shader to the pixel shader, by its use. Empty: one that is not carried.
static string vary(const ShaderInfo::Io &i, bool pixel) {
    if (i.usage == 5 && i.index < 10) return "t" + std::to_string(i.index);
    if (i.usage == 10 && i.index < 2) return "d" + std::to_string(i.index);
    if (i.usage == 11) return "fog";
    if (!pixel && i.usage == 0) return "pos";
    if (!pixel && i.usage == 4) return "psize";
    return "";
}

ShaderInfo shader_scan(const uint32_t *p) {
    ShaderInfo s; const uint32_t *b = p;
    uint32_t v = *p++;
    s.pixel = v >> 16 == 0xffff; s.major = v >> 8 & 255; s.minor = v & 255;
    if ((v >> 16 != 0xffff && v >> 16 != 0xfffe) || s.major < 1 || s.major > 3) return s;
    while (*p != 0xffff) {
        unsigned op = *p & 0xffff; int n = length(*p, s.major, s.minor); const uint32_t *a = p + 1;
        p += n + 1;
        if (p - b > 65536) return s;
        if (op == 0xfffe || op == 0xfffd || op == NOP) continue;
        if (op == DCL) {
            int t = rtype(a[1]), r = a[1] & 0x7ff;
            if (t == R_SAMPLER) { s.samplers |= 1 << r; s.type[r] = a[0] >> 27 & 15; }
            else if (s.major == 3 && t == (s.pixel ? R_INPUT : R_TEXOUT)) { ShaderInfo::Io i = {uint8_t(a[0] & 31), uint8_t(a[0] >> 16 & 15), uint8_t(r), uint8_t(a[1] >> 16 & 15)}; if (vary(i, s.pixel).empty()) return s; if (i.usage == 4) s.writes_psize = true; s.io.push_back(i); }
            else if (!s.pixel) s.in.push_back({uint8_t(a[0] & 31), uint8_t(a[0] >> 16 & 15), uint8_t(r)});
            continue;
        }
        if (op == DEF) { ShaderInfo::Def d; d.reg = a[0] & 0x7ff; memcpy(d.v, a + 1, 16); s.defs.push_back(d); continue; }
        if (op == DEFI) { ShaderInfo::DefI d; d.reg = a[0] & 0x7ff; memcpy(d.v, a + 1, 16); s.defi.push_back(d); continue; }
        if (op == DEFB) { s.defb.push_back({int(a[0] & 0x7ff), a[1] != 0}); continue; }
        if (s.pixel && s.major == 1 && op >= TEXBEM && op <= TEXM3x3VSPEC && op != TEXM3x2PAD && op != TEXM3x3PAD) s.samplers |= 1 << (a[0] & 0x7ff);
        if (s.pixel && s.major == 1 && (op == TEX || op == TEXREG2RGB || op == TEXDP3TEX)) s.samplers |= 1 << (a[0] & 0x7ff);
        for (int k = 0; k < n; k++) {
            if (!(a[k] >> 31)) continue;
            int t = rtype(a[k]), r = a[k] & 0x7ff;
            if (t == R_CONST) { int m = op >= M4x4 && op <= M3x2 && k == 2 ? (op == M4x4 || op == M3x4 ? 4 : op == M3x2 ? 2 : 3) : 1; if (a[k] & 0x2000) s.relative = true; if (r + m > s.nconst) s.nconst = r + m; }
            if (!s.pixel && t == R_RAST && k == 0) { if (r == 1) s.writes_fog = true; if (r == 2) s.writes_psize = true; }
            if (s.pixel && t == R_DEPTH) s.writes_depth = true;
            if (s.pixel && t == R_MISC && r == 1) return s;                // which side faces us
        }
    }
    if (s.relative) s.nconst = 256;
    s.words = unsigned(p + 1 - b); s.ok = true;
    return s;
}

struct Out {
    string s; int ind = 1;
    void operator()(const char *f, ...) __attribute__((format(printf, 2, 3))) {
        char b[2048]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); s.append(ind * 2, ' '); s += b; s += '\n';
    }
};
static string fmt(const char *f, ...) { char b[1024]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); return b; }

static const char *HEAD = R"(#include <metal_stdlib>
using namespace metal;
struct VUni { float4 half_; float4 plane[6]; int4 i[16]; float4 fog; float4 psize; uint b; };
struct Light { float4 pos, dir, diffuse, specular, ambient, att, spot; };
struct FVUni { float4x4 wv[4]; float4 nrm[3]; float4x4 proj; float4x4 tex[8]; float4 ambient, md, ma, ms, me; float4 vp; float4 scale; Light light[8]; };
struct PUni { float4 fogcolor; float4 fog; float4 ref; float4 factor; float4 bump[8]; float4 lum[8]; int4 i[16]; uint b; };
struct FI { float4 pos [[position]]; float4 d0 [[user(d0)]]; float4 d1 [[user(d1)]]; float4 t0 [[user(t0)]]; float4 t1 [[user(t1)]]; float4 t2 [[user(t2)]]; float4 t3 [[user(t3)]]; float4 t4 [[user(t4)]]; float4 t5 [[user(t5)]]; float4 t6 [[user(t6)]]; float4 t7 [[user(t7)]]; float fog [[user(fog)]];
#ifdef SM3
  float4 t8 [[user(t8)]]; float4 t9 [[user(t9)]];
#endif
};
static inline float rcp_(float x) { return x == 0 ? FLT_MAX : 1 / x; }
static inline float rsq_(float x) { return x == 0 ? FLT_MAX : rsqrt(abs(x)); }
static inline float log_(float x) { return x == 0 ? -FLT_MAX : log2(abs(x)); }
static inline float4 lit_(float4 s) { float4 r = float4(1, 0, 0, 1); if (s.x > 0) { r.y = s.x; if (s.y > 0) r.z = pow(s.y, clamp(s.w, -127.9961f, 127.9961f)); } return r; }
static inline float3 nrm_(float3 v) { float d = dot(v, v); return d == 0 ? float3(0) : v * rsqrt(d); }
)";
static string vout(bool points, bool clip, bool more = false) {
    string s = "struct VO { float4 pos [[position, invariant]]; float4 d0 [[user(d0)]]; float4 d1 [[user(d1)]]; ";
    for (int k = 0; k < (more ? 10 : 8); k++) s += fmt("float4 t%d [[user(t%d)]]; ", k, k);
    s += "float fog [[user(fog)]]; ";
    if (points) s += "float psize [[point_size]]; ";
    if (clip) s += "float clip [[clip_distance]] [6]; ";
    return s + "};\n";
}

struct Tr {
    const ShaderInfo &si; Out o; const PKey *pk = nullptr; int loops = 0; bool phase2 = false;
    Tr(const ShaderInfo &s) : si(s) {}
    bool ps() const { return si.pixel; }
    string reg(uint32_t t, uint32_t rel, bool dst) {
        int r = t & 0x7ff, k = rtype(t);
        switch (k) {
        case R_TEMP: return fmt("r%d", r);
        case R_INPUT: return fmt("v%d", r);
        case R_CONST: case R_CONST2: case R_CONST3: case R_CONST4: {
            if (k != R_CONST) r += 2048 * (k - R_CONST2 + 1);
            if (t & 0x2000) { string x = rel ? fmt("%s.%c", rtype(rel) == R_LOOP ? "int4(aL)" : "a0", "xyzw"[rel >> 16 & 3]) : "a0.x"; return fmt("CR(%d + %s)", r, x.c_str()); }
            for (auto &d : si.defs) if (d.reg == r) return fmt("k%d", r);
            return ps() && si.major == 1 ? fmt("clamp(c[%d], -1.0f, 1.0f)", r) : fmt("c[%d]", r);
        }
        case R_ADDR: return ps() ? fmt("t%d", r) : string("a0");
        case R_RAST: return r == 0 ? "oPos" : r == 1 ? "oFog" : "oPts";
        case R_ATTR: return fmt("oD%d", r);
        case R_TEXOUT: return fmt("oT%d", r);
        case R_CONSTI: for (auto &d : si.defi) if (d.reg == r) return fmt("float4(%d,%d,%d,%d)", d.v[0], d.v[1], d.v[2], d.v[3]); return fmt("float4(u.i[%d])", r);
        case R_COLOR: return fmt("oC%d", r);
        case R_DEPTH: return "oDepth";
        case R_LOOP: return "float4(aL)";
        case R_MISC: return "float4(floor(in.pos.xy), 0, 0)";
        case R_BOOL: for (auto &d : si.defb) if (d.first == r) return d.second ? "true" : "false"; return fmt("((u.b >> %d & 1u) != 0)", r);
        }
        return "float4(0)";
    }
    string src(const uint32_t *&p) {
        uint32_t t = *p++, rel = 0;
        if ((t & 0x2000) && si.major >= 2) rel = *p++;
        return val(t, rel);
    }
    string val(uint32_t t, uint32_t rel) {
        string s = reg(t, rel, false);
        if (rtype(t) == R_BOOL) return s;
        int sw = t >> 16 & 255, m = t >> 24 & 15;
        if (sw != 0xe4) { s += '.'; for (int k = 0; k < 4; k++) s += "xyzw"[sw >> 2 * k & 3]; }
        switch (m) {
        case 1: return "(-" + s + ")"; case 2: return "(" + s + " - 0.5f)"; case 3: return "(0.5f - " + s + ")"; case 4: return "(" + s + " * 2 - 1)"; case 5: return "(1 - " + s + " * 2)"; case 6: return "(1 - " + s + ")"; case 7: return "(" + s + " * 2)"; case 8: return "(" + s + " * -2)";
        case 9: return "DZ(" + s + ")"; case 10: return "DW(" + s + ")"; case 11: return "abs(" + s + ")"; case 12: return "(-abs(" + s + "))";
        }
        return s;
    }
    static string mask(uint32_t t) { int m = t >> 16 & 15; if (m == 15) return ""; string s = "."; for (int k = 0; k < 4; k++) if (m >> k & 1) s += "xyzw"[k]; return s; }
    void put(uint32_t d, string e, bool scalar = false) {               // e: float4, or one float for all
        int sh = d >> 24 & 15; if (sh >= 8) sh -= 16; bool sat = d >> 20 & 1; string m = mask(d);
        if (!(d >> 16 & 15)) return;
        if (scalar) e = "float4(" + e + ")";
        if (sh) e = "(" + e + ")" + (sh > 0 ? fmt(" * %d", 1 << sh) : fmt(" * %.6ff", 1.0 / (1 << -sh)));
        if (sat) e = "saturate(" + e + ")";
        string r = reg(d, 0, true);
        if (rtype(d) == R_ADDR && !ps()) { o("a0%s = int4(%s(%s))%s;", m.c_str(), si.major == 1 ? "floor" : "rint", e.c_str(), m.c_str()); return; }
        if (co) { o("float4 co_ = %s;", e.c_str()); pend = r + m + " = co_" + m + ";"; return; }
        o("%s%s = (%s)%s;", r.c_str(), m.c_str(), e.c_str(), m.c_str());
    }
    bool co = false; string pend;
    string samp(int s, const string &c, const char *extra = "") {        // sample stage s at float4 c
        int t = si.type[s] ? si.type[s] : pk->tex[s] ? pk->tex[s] : 2;
        const char *sw = t == 2 ? ".xy" : ".xyz";
        return fmt("tx%d.sample(sm%d, (%s)%s%s)", s, s, c.c_str(), sw, extra);
    }
    string tproj(int s) {                                                // the coordinates of stage s in ps 1.1-1.3
        int d = pk->proj[s]; if (!d) return fmt("i%d", s);
        return fmt("(i%d / i%d.%c)", s, s, "xxyzw"[d]);
    }
    bool body(const uint32_t *p) {
        p++; int pads = 0; string pad[3];
        while (*p != 0xffff) {
            uint32_t t = *p; unsigned op = t & 0xffff; int n = length(t, si.major, si.minor); const uint32_t *a = p + 1; p += n + 1;
            if (op == 0xfffe || op == NOP || op == DCL || op == DEF || op == DEFI || op == DEFB) continue;
            if (op == 0xfffd) { phase2 = true; continue; }
            if (!ps() && op >= TEXCOORD && op <= TEXM3x3VSPEC) return false;
            // two instructions at once: the second must not see what the first writes
            bool follow = ps() && si.major == 1 && *p != 0xffff && (*p >> 30 & 1) && (*p & 0xffff) != 0xfffe;
            if (follow && !co) { o("{"); o.ind++; co = true; } else if (co) { co = false; closing = true; }
            uint32_t d = n ? a[0] : 0; const uint32_t *q = a + 1; int dn = d & 0x7ff;
            auto S0 = [&] { return src(q); };
            string x, y, z;
            switch (op) {
            case MOV: case MOVA: put(d, S0()); break;
            case ADD: x = S0(); y = S0(); put(d, x + " + " + y); break;
            case SUB: x = S0(); y = S0(); put(d, x + " - " + y); break;
            case MUL: x = S0(); y = S0(); put(d, x + " * " + y); break;
            case MAD: x = S0(); y = S0(); z = S0(); put(d, x + " * " + y + " + " + z); break;
            case RCP: put(d, "rcp_((" + S0() + ")." + one(a[1]) + ")", true); break;
            case RSQ: put(d, "rsq_((" + S0() + ")." + one(a[1]) + ")", true); break;
            case DP3: x = S0(); y = S0(); put(d, "dot((" + x + ").xyz, (" + y + ").xyz)", true); break;
            case DP4: x = S0(); y = S0(); put(d, "dot(" + x + ", " + y + ")", true); break;
            case MIN: x = S0(); y = S0(); put(d, "min(" + x + ", " + y + ")"); break;
            case MAX: x = S0(); y = S0(); put(d, "max(" + x + ", " + y + ")"); break;
            case SLT: x = S0(); y = S0(); put(d, "float4(" + x + " < " + y + ")"); break;
            case SGE: x = S0(); y = S0(); put(d, "float4(" + x + " >= " + y + ")"); break;
            case EXP: put(d, "exp2((" + S0() + ")." + one(a[1]) + ")", true); break;
            case LOG: case LOGP: put(d, "log_((" + S0() + ")." + one(a[1]) + ")", true); break;
            case EXPP: x = S0(); if (si.major == 1) { x = "(" + x + ").w"; put(d, "float4(exp2(floor(" + x + ")), fract(" + x + "), exp2(" + x + "), 1)"); } else put(d, "exp2((" + x + ")." + one(a[1]) + ")", true); break;
            case LIT: put(d, "lit_(" + S0() + ")"); break;
            case DST: x = S0(); y = S0(); put(d, "float4(1, (" + x + ").y * (" + y + ").y, (" + x + ").z, (" + y + ").w)"); break;
            case LRP: x = S0(); y = S0(); z = S0(); put(d, "mix(" + z + ", " + y + ", " + x + ")"); break;
            case FRC: put(d, "fract(" + S0() + ")"); break;
            case ABS: put(d, "abs(" + S0() + ")"); break;
            case POW: x = S0(); y = S0(); put(d, "pow(abs((" + x + ")." + one(a[1]) + "), (" + y + ").x)", true); break;
            case CRS: x = S0(); y = S0(); put(d, "float4(cross((" + x + ").xyz, (" + y + ").xyz), 0)"); break;
            case SGN: put(d, "sign(" + S0() + ")"); break;
            case NRM: x = S0(); o("{ float4 n_ = %s; n_ *= dot(n_.xyz, n_.xyz) == 0 ? 0 : rsqrt(dot(n_.xyz, n_.xyz));", x.c_str()); put(d, "n_"); o("}"); break;
            case SINCOS: x = "(" + S0() + ").x"; put(d, "float4(cos(" + x + "), sin(" + x + "), 0, 0)"); break;
            case M4x4: case M4x3: case M3x4: case M3x3: case M3x2: {
                bool four = op == M4x4 || op == M4x3; int rows = op == M4x4 || op == M3x4 ? 4 : op == M3x2 ? 2 : 3; x = S0(); string e = "float4(";
                uint32_t m = a[2], rel = (m & 0x2000) && si.major >= 2 ? a[3] : 0;
                for (int k = 0; k < 4; k++) { if (k) e += ", "; e += k < rows ? four ? "dot(" + x + ", " + val(m + k, rel) + ")" : "dot((" + x + ").xyz, (" + val(m + k, rel) + ").xyz)" : string("0"); }
                put(d, e + ")"); break;
            }
            case CMP: x = S0(); y = S0(); z = S0(); put(d, "select(" + z + ", " + y + ", " + x + " >= 0)"); break;
            case CND: x = S0(); y = S0(); z = S0(); if (si.minor < 4) { put(d, "(r0.w > 0.5f ? " + y + " : " + z + ")"); } else put(d, "select(" + z + ", " + y + ", " + x + " > 0.5f)"); break;
            case DP2ADD: x = S0(); y = S0(); z = S0(); put(d, "dot((" + x + ").xy, (" + y + ").xy) + (" + z + ").x", true); break;
            case BEM: x = S0(); y = S0(); put(d, fmt("float4((%s).xy + u.bump[%d].xy * (%s).x + u.bump[%d].zw * (%s).y, 0, 0)", x.c_str(), dn, y.c_str(), dn, y.c_str())); break;
            // ---- control
            case IF: o("if (%s) {", boolean(a[0]).c_str()); o.ind++; break;
            case IFC: { const uint32_t *w = a; x = src(w); y = src(w); static const char *c[] = {"", ">", "==", ">=", "<", "!=", "<="}; o("if ((%s).x %s (%s).x) {", x.c_str(), c[t >> 16 & 7], y.c_str()); o.ind++; break; }
            case ELSE: o.ind--; o("} else {"); o.ind++; break;
            case ENDIF: o.ind--; o("}"); break;
            case REP: x = val(a[0], 0); o("for (int l%d = 0; l%d < int((%s).x); l%d++) {", loops, loops, x.c_str(), loops); loops++; o.ind++; break;
            case LOOP: x = val(a[1], 0); o("aL = int((%s).y); for (int l%d = 0; l%d < int((%s).x); l%d++, aL += int((%s).z)) {", x.c_str(), loops, loops, x.c_str(), loops, x.c_str()); loops++; o.ind++; break;
            case ENDREP: case ENDLOOP: o.ind--; o("}"); break;
            case BREAK: o("break;"); break;
            case BREAKC: { const uint32_t *w = a; x = src(w); y = src(w); static const char *c[] = {"", ">", "==", ">=", "<", "!=", "<="}; o("if ((%s).x %s (%s).x) break;", x.c_str(), c[t >> 16 & 7], y.c_str()); break; }
            case RET: break;
            // ---- textures
            case TEXKILL: if (si.major == 1 && si.minor < 4) o("if (any(i%d.xyz < 0)) discard_fragment();", dn); else { string m = mask(d); if (m.empty()) m = si.major == 1 ? ".xyz" : ""; o("if (any(%s%s < 0)) discard_fragment();", reg(d, 0, false).c_str(), m.c_str()); } break;
            case TEXCOORD: if (si.minor == 4) put(d, S0()); else put(d, fmt("float4(saturate(i%d.xyz), 1)", dn)); break;
            case TEX:
                if (si.major == 1 && si.minor < 4) put(d, samp(dn, tproj(dn)));
                else if (si.major == 1) { x = S0(); put(d, samp(dn, x)); }
                else { x = S0(); int s = a[2] & 0x7ff; int c = t >> 16 & 3; put(d, val(0x80000000u | (a[2] & 0x00ff0000) | R_SAMPLER << 0, 0).empty() ? "" : c == 1 ? samp(s, fmt("(%s) / (%s).w", x.c_str(), x.c_str())) : c == 2 ? samp(s, x, fmt(", bias((%s).w)", x.c_str()).c_str()) : samp(s, x)); }
                break;
            case TEXLDD: { x = S0(); int s = a[2] & 0x7ff, ty = si.type[s]; q = a + 3; y = S0(); z = S0(); const char *sw = ty == 3 || ty == 4 ? ".xyz" : ".xy"; put(d, samp(s, x, fmt(", gradient%s((%s)%s, (%s)%s)", ty == 3 ? "cube" : ty == 4 ? "3d" : "2d", y.c_str(), sw, z.c_str(), sw).c_str())); break; }
            case DSX: put(d, "dfdx(" + S0() + ")"); break;
            case DSY: put(d, "dfdy(" + S0() + ")"); break;
            case TEXLDL: x = S0(); put(d, samp(a[2] & 0x7ff, x, fmt(", level((%s).w)", x.c_str()).c_str())); break;
            case TEXBEM: case TEXBEML: x = S0(); o("{ float4 b_ = i%d; b_.xy += u.bump[%d].xy * (%s).x + u.bump[%d].zw * (%s).y;", dn, dn, x.c_str(), dn, x.c_str()); y = samp(dn, "b_"); if (op == TEXBEML) y = "(" + y + fmt(") * saturate((%s).z * u.lum[%d].x + u.lum[%d].y)", x.c_str(), dn, dn); put(d, y); o("}"); break;
            case TEXREG2AR: x = S0(); put(d, samp(dn, "(" + x + ").wxyz")); break;
            case TEXREG2GB: x = S0(); put(d, samp(dn, "(" + x + ").yzxw")); break;
            case TEXREG2RGB: x = S0(); put(d, samp(dn, x)); break;
            case TEXDP3: x = S0(); put(d, fmt("dot(i%d.xyz, (%s).xyz)", dn, x.c_str()), true); break;
            case TEXDP3TEX: x = S0(); put(d, samp(dn, fmt("float4(dot(i%d.xyz, (%s).xyz), 0, 0, 0)", dn, x.c_str()))); break;
            case TEXM3x2PAD: case TEXM3x3PAD: x = S0(); pad[pads++ % 3] = fmt("dot(i%d.xyz, (%s).xyz)", dn, x.c_str()); break;
            case TEXM3x2TEX: x = S0(); put(d, samp(dn, fmt("float4(%s, dot(i%d.xyz, (%s).xyz), 0, 0)", pad[0].c_str(), dn, x.c_str()))); pads = 0; break;
            case TEXM3x3: case TEXM3x3TEX: case TEXM3x3SPEC: case TEXM3x3VSPEC: {
                x = S0(); string v = fmt("float4(%s, %s, dot(i%d.xyz, (%s).xyz), 1)", pad[0].c_str(), pad[1].c_str(), dn, x.c_str()); pads = 0;
                if (op == TEXM3x3) { put(d, v); break; }
                if (op == TEXM3x3TEX) { put(d, samp(dn, v)); break; }
                y = op == TEXM3x3SPEC ? "(" + S0() + ").xyz" : fmt("float3(i%d.w, i%d.w, i%d.w)", dn - 2, dn - 1, dn);
                o("{ float3 n_ = (%s).xyz, e_ = %s; float4 m_ = float4(2 * dot(n_, e_) * rcp_(dot(n_, n_)) * n_ - e_, 1);", v.c_str(), y.c_str()); put(d, samp(dn, "m_")); o("}"); break;
            }
            case TEXDEPTH: o("oDepth.x = r5.x / min(r5.y, 1.0f);"); break;
            case TEXM3x2DEPTH: pads = 0; break;
            default: fprintf(stderr, "[shader] %s %d.%d: instruction %u\n", ps() ? "ps" : "vs", si.major, si.minor, op); return false;
            }
            if (closing) { o("%s", pend.c_str()); pend.clear(); o.ind--; o("}"); closing = false; }
        }
        return true;
    }
    bool closing = false;
    static char one(uint32_t) { return 'x'; }
    string boolean(uint32_t t) { string s = reg(t, 0, false); return (t >> 24 & 15) == 13 ? "!" + s : s; }
};

static const char *VEND = R"(  o.pos = oPos; o.d0 = saturate(oD0); o.d1 = saturate(oD1); o.fog = oFog.x;
  o.t0 = oT0; o.t1 = oT1; o.t2 = oT2; o.t3 = oT3; o.t4 = oT4; o.t5 = oT5; o.t6 = oT6; o.t7 = oT7;
)";
static const char *texname(int t) { return t == 3 ? "texturecube<float>" : t == 4 ? "texture3d<float>" : "texture2d<float>"; }
string shader_vertex(const uint32_t *code, const ShaderInfo &si, const VKey &k) {
    Tr t(si); const bool three = si.major == 3; string s = HEAD; s += vout(k.points, k.clip, three);
    s += "struct VI {";
    for (auto &i : si.in) s += fmt(" %s a%d [[attribute(%d)]];", k.sint >> i.reg & 1 ? "int4" : k.uint_ >> i.reg & 1 ? "uint4" : "float4", i.reg, i.reg);
    s += " };\n#define CR(n) c[clamp(int(n), 0, 255)]\n";
    string tex; for (int j = 0; j < 4; j++) if (si.samplers >> j & 1) tex += fmt(", %s tx%d [[texture(%d)]], sampler sm%d [[sampler(%d)]]", texname(si.type[j]), j, j, j, j);
    s += fmt("vertex VO vs(%sconstant float4 *c [[buffer(0)]], constant VUni &u [[buffer(1)]]%s) {\n  VO o; int4 a0 = 0; int aL = 0; (void)a0; (void)aL;\n", si.in.empty() ? "" : "VI in [[stage_in]], ", tex.c_str());
    for (int r = 0; r < (three ? 32 : 12); r++) s += fmt("  float4 r%d = 0;", r);
    s += "\n  float4 oPos = 0, oFog = 1, oPts = u.psize.x, oD0 = 1, oD1 = 0, oT0 = 0, oT1 = 0, oT2 = 0, oT3 = 0, oT4 = 0, oT5 = 0, oT6 = 0, oT7 = 0;\n";
    if (three) s += "  float4 oT8 = 0, oT9 = 0, oT10 = 0, oT11 = 0;\n";
    for (auto &i : si.in) s += fmt("  float4 v%d = float4(in.a%d);\n", i.reg, i.reg);
    for (auto &d : si.defs) s += fmt("  const float4 k%d = float4(%#.9gf, %#.9gf, %#.9gf, %#.9gf);\n", d.reg, d.v[0], d.v[1], d.v[2], d.v[3]);
    if (!t.body(code)) return "";
    s += t.o.s;
    if (!three) s += VEND;
    else {                                                   // each output by its use; colours are not limited here
        s += "  o.pos = 0; o.d0 = 1; o.d1 = 0; o.fog = 1;\n"; for (int j = 0; j < 10; j++) s += fmt("  o.t%d = 0;", j);
        for (auto &i : si.io) { string v = vary(i, false), m = Tr::mask(i.mask << 16); if (v == "psize") s += fmt("  oPts = oT%d%s;\n", i.reg, m.empty() ? "" : m.substr(0, 2).c_str()); else if (v == "fog") s += fmt("  o.fog = oT%d.%c;\n", i.reg, m.empty() ? 'x' : m[1]); else s += fmt("  o.%s%s = oT%d%s;%s\n", v.c_str(), m.c_str(), i.reg, m.c_str(), v == "pos" ? " oPos = o.pos;" : ""); }
    }
    if (k.points) s += "  o.psize = clamp(oPts.x, u.psize.y, u.psize.z);\n";
    if (k.clip) for (int j = 0; j < 6; j++) s += k.clip >> j & 1 ? fmt("  o.clip[%d] = dot(oPos, u.plane[%d]);\n", j, j) : fmt("  o.clip[%d] = 1;\n", j);
    return s + "  o.pos.xyz += u.half_.xyz * o.pos.w;\n  return o;\n}\n";
}

static string pixel_open(const PKey &k, uint32_t samplers, const uint8_t *type, bool depth) {
    string s = HEAD;
    if (depth) s += "struct PO { float4 c [[color(0)]]; float z [[depth(any)]]; };\n";
    s += fmt("fragment %s ps(FI in [[stage_in]], constant float4 *c [[buffer(0)]], constant PUni &u [[buffer(1)]]", depth ? "PO" : "float4");
    for (int j = 0; j < 16; j++) if (samplers >> j & 1) s += fmt(", %s tx%d [[texture(%d)]], sampler sm%d [[sampler(%d)]]", texname(type[j] ? type[j] : k.tex[j]), j, j, j, j);
    if (k.points) s += ", float2 pc [[point_coord]]";
    s += ") {\n";
    if (k.points) for (int j = 0; j < 8; j++) s += fmt("  in.t%d = float4(pc, 0, 1);\n", j);
    return s;
}
static string pixel_close(const PKey &k, bool depth) {
    string s;
    static const char *cmp[] = {"", "false", "a_ < u.ref.x", "a_ == u.ref.x", "a_ <= u.ref.x", "a_ > u.ref.x", "a_ != u.ref.x", "a_ >= u.ref.x"};
    if (k.alpha > 0 && k.alpha < 8) s += fmt("  { float a_ = rint(saturate(oC0.w) * 255); if (!(%s)) discard_fragment(); }\n", cmp[k.alpha]);
    if (k.fog) {
        string f = k.fog == 1 ? "in.fog" : k.fog_w ? "(1 / in.pos.w)" : "in.pos.z";
        if (k.fog == 2) f = "exp(-" + f + " * u.fog.z)"; else if (k.fog == 3) f = "exp(-pow(" + f + " * u.fog.z, 2))"; else if (k.fog == 4) f = "((u.fog.x - " + f + ") * u.fog.y)";
        s += "  oC0.xyz = mix(u.fogcolor.xyz, saturate(oC0.xyz), saturate(" + f + "));\n";
    }
    return s + (depth ? "  PO o_; o_.c = oC0; o_.z = oDepth.x; return o_;\n}\n" : "  return oC0;\n}\n");
}
string shader_pixel(const uint32_t *code, const ShaderInfo &si, const PKey &key) {
    PKey k = key; const bool three = si.major == 3; if (three) k.fog = 0;      // version 3 does its own fog
    Tr t(si); t.pk = &k; string s = (three ? "#define SM3\n" : "") + pixel_open(k, si.samplers, si.type, si.writes_depth);
    s.insert(s.find("fragment"), "#define DZ(x) ((x) * rcp_((x).z))\n#define DW(x) ((x) * rcp_((x).w))\n");
    for (int j = 0; j < (si.major == 1 ? 6 : 32); j++) s += fmt("  float4 r%d = 0;", j);
    if (three) {
        s += "\n "; for (int j = 0; j < 10; j++) s += fmt(" float4 v%d = 0;", j);
        for (auto &i : si.io) { string v = vary(i, true), m = Tr::mask(i.mask << 16); s += v == "fog" ? fmt("\n  v%d%s = in.fog;", i.reg, m.c_str()) : fmt("\n  v%d%s = in.%s%s;", i.reg, m.c_str(), v.c_str(), m.c_str()); }
    } else s += "\n  float4 v0 = saturate(in.d0), v1 = saturate(in.d1);";
    s += "\n  float4 oC0 = 0, oC1 = 0, oC2 = 0, oC3 = 0, oDepth = 0;\n";
    for (int j = 0; j < 8; j++) s += si.major == 1 && si.minor < 4 ? fmt("  float4 i%d = in.t%d, t%d = 0;\n", j, j, j) : fmt("  float4 t%d = in.t%d;\n", j, j);
    for (auto &d : si.defs) s += fmt("  const float4 k%d = float4(%#.9gf, %#.9gf, %#.9gf, %#.9gf);\n", d.reg, d.v[0], d.v[1], d.v[2], d.v[3]);
    if (!t.body(code)) return "";
    s += t.o.s;
    if (si.major == 1) s += "  oC0 = r0;\n";
    return s + pixel_close(k, si.writes_depth);
}

// ---------------------------------------------------------------- the fixed-function pipeline
string fixed_vertex(const FVKey &k) {                        // attributes: 0 position, 1 normal, 2 diffuse, 3 specular, 4 blend weights, 5 point size, 8+ texture coordinates
    string s = HEAD; s += vout(k.points, k.clip); s += "struct VI { float4 pos [[attribute(0)]];";
    if (k.normal) s += " float3 n [[attribute(1)]];"; if (k.diffuse) s += " float4 d [[attribute(2)]];"; if (k.specular) s += " float4 s [[attribute(3)]];"; if (k.blend) s += " float4 w [[attribute(4)]];"; if (k.psize) s += " float ps [[attribute(5)]];";
    for (int j = 0; j < k.texcoords; j++) if (k.in[j]) s += fmt(" float4 t%d [[attribute(%d)]];", j, 8 + j);
    s += " };\nvertex VO vs(VI in [[stage_in]], constant VUni &u [[buffer(1)]], constant FVUni &f [[buffer(2)]]) {\n  VO o; float4 oT[8]; for (int j = 0; j < 8; j++) oT[j] = 0;\n  float4 oD0 = 1, oD1 = 0; float oFog = 1; float4 p; float3 n = 0;\n";
    s += string("  float4 vd = ") + (k.diffuse ? "in.d" : "float4(1)") + ", vs_ = " + (k.specular ? "in.s" : "float4(0)") + "; (void)vd; (void)vs_;\n";
    if (k.rhw) {
        s += "  float w = in.pos.w == 0 ? 1 : 1 / in.pos.w; p = float4(0);\n  o.pos = float4((in.pos.x - f.vp.x) * f.vp.z * 2 - 1, 1 - (in.pos.y - f.vp.y) * f.vp.w * 2, in.pos.z, 1) * w;\n";
        if (k.normal) s += "  n = in.n;\n";
    } else {
        s += "  float4 q = float4(in.pos.xyz, 1);\n";
        if (!k.blend) s += "  p = f.wv[0] * q;\n";
        else { s += "  float l_ = 1; p = 0;\n"; for (int j = 0; j < k.blend; j++) s += fmt("  p += (f.wv[%d] * q) * in.w[%d]; l_ -= in.w[%d];\n", j, j, j); s += fmt("  p += (f.wv[%d] * q) * l_;\n", k.blend); }
        if (k.normal) s += string("  n = in.n.x * f.nrm[0].xyz + in.n.y * f.nrm[1].xyz + in.n.z * f.nrm[2].xyz;\n") + (k.normalize ? "  n = nrm_(n);\n" : "");
        s += "  o.pos = f.proj * p;\n";
    }
    auto msrc = [&](int src, const char *m) { return src == 1 && k.diffuse ? string("vd") : src == 2 && k.specular ? string("vs_") : string("f.") + m; };
    if (k.lighting && !k.rhw) {
        s += "  float4 md = " + msrc(k.src_d, "md") + ", ma = " + msrc(k.src_a, "ma") + ", ms = " + msrc(k.src_s, "ms") + ", me = " + msrc(k.src_e, "me") + ";\n  float3 D = 0, A = f.ambient.xyz, S = 0; float3 V = " + (k.local ? "nrm_(-p.xyz)" : "float3(0, 0, -1)") + "; (void)V; (void)ms;\n";
        for (int j = 0; j < 8; j++) if (k.light[j]) {
            s += fmt("  { constant Light &l = f.light[%d]; ", j);
            if (k.light[j] == 3) s += "float3 L = -l.dir.xyz; float at = 1;";
            else s += "float3 L = l.pos.xyz - p.xyz; float d = length(L); L = d == 0 ? float3(0) : L / d; float at = d > l.att.w ? 0 : rcp_(l.att.x + d * (l.att.y + d * l.att.z));";
            if (k.light[j] == 2) s += " float rho = dot(-L, l.dir.xyz); at *= rho > l.spot.x ? 1 : rho <= l.spot.y ? 0 : pow((rho - l.spot.y) / (l.spot.x - l.spot.y), l.spot.z);";
            s += " A += l.ambient.xyz * at; float nl = max(dot(n, L), 0.0f); D += l.diffuse.xyz * (nl * at);";
            if (k.spec_on) s += " float nh = dot(n, nrm_(L + V)); if (nl > 0 && nh > 0) S += l.specular.xyz * (pow(nh, f.scale.w) * at);";
            s += " }\n";
        }
        s += "  oD0 = float4(saturate(me.xyz + ma.xyz * A + md.xyz * D), saturate(md.w)); oD1 = float4(saturate(ms.xyz * S), 0);\n";
    } else s += "  oD0 = vd; oD1 = vs_;\n";
    if (k.fog) {
        string d = k.range ? "length(p.xyz)" : "abs(p.z)";
        s += "  oFog = " + (k.fog == 1 ? "exp(-" + d + " * u.fog.z)" : k.fog == 2 ? "exp(-pow(" + d + " * u.fog.z, 2))" : "(u.fog.x - " + d + ") * u.fog.y") + ";\n";
    } else if (k.specular) s += "  oFog = vs_.w;\n";
    for (int j = 0; j < 8; j++) {
        int g = k.gen[j], ix = k.index[j], n = 0; string c;
        if (g == 1) c = "float4(n, 1)", n = 3; else if (g == 2) c = "float4(p.xyz, 1)", n = 3; else if (g == 3) c = "float4(reflect(nrm_(p.xyz), n), 1)", n = 3;
        else if (g == 4) { s += "  float3 sp_ = reflect(nrm_(p.xyz), n); float sm_ = 2 * sqrt(sp_.x * sp_.x + sp_.y * sp_.y + (sp_.z + 1) * (sp_.z + 1));\n"; c = "float4(sp_.x / sm_ + 0.5f, sp_.y / sm_ + 0.5f, 0, 1)"; n = 2; }
        else { if (ix >= k.texcoords || !k.in[ix]) continue; n = k.in[ix]; c = fmt("in.t%d", ix); if (k.count[j]) c = n == 1 ? "float4(" + c + ".x, 1, 0, 0)" : n == 2 ? "float4(" + c + ".xy, 1, 0)" : n == 3 ? "float4(" + c + ".xyz, 1)" : c; }
        if (k.count[j] && !k.rhw) s += fmt("  oT[%d] = f.tex[%d] * %s;\n", j, j, c.c_str()); else s += fmt("  oT[%d] = %s;\n", j, c.c_str());
    }
    s += "  o.d0 = oD0; o.d1 = oD1; o.fog = oFog;\n"; for (int j = 0; j < 8; j++) s += fmt("  o.t%d = oT[%d];", j, j); s += "\n";
    if (k.points) { s += string("  float ps_ = ") + (k.psize ? "in.ps" : "u.psize.x") + ";\n"; if (k.pscale) s += "  { float d = length(p.xyz); ps_ = f.vp.w == 0 ? ps_ : ps_ / f.vp.w * rsq_(f.scale.x + d * (f.scale.y + d * f.scale.z)); }\n"; s += "  o.psize = clamp(ps_, u.psize.y, u.psize.z);\n"; }
    if (k.clip) for (int j = 0; j < 6; j++) s += k.clip >> j & 1 ? fmt("  o.clip[%d] = dot(%s, u.plane[%d]);\n", j, k.rhw ? "o.pos" : "float4(p.xyz, 1)", j) : fmt("  o.clip[%d] = 1;\n", j);
    return s + "  o.pos.xyz += u.half_.xyz * o.pos.w;\n  return o;\n}\n";
}

static string arg(int a, int st) {
    string s; switch (a & 15) { case 0: s = "in.d0"; break; case 1: s = "cur"; break; case 2: s = fmt("tex%d", st); break; case 3: s = "u.factor"; break; case 4: s = "in.d1"; break; case 5: s = "tmp"; break; default: s = "float4(1)"; }
    if (a & 32) s += ".wwww"; if (a & 16) s = "(1 - " + s + ")"; return s;
}
static string combine(int op, const string &a, const string &b, const string &c, int st) {
    switch (op) {
    case 2: return a; case 3: return b; case 4: return a + " * " + b; case 5: return a + " * " + b + " * 2"; case 6: return a + " * " + b + " * 4"; case 7: return a + " + " + b; case 8: return a + " + " + b + " - 0.5f"; case 9: return "(" + a + " + " + b + " - 0.5f) * 2";
    case 10: return a + " - " + b; case 11: return a + " + " + b + " - " + a + " * " + b; case 12: return "mix(" + b + ", " + a + ", in.d0.w)"; case 13: return fmt("mix(%s, %s, tex%d.w)", b.c_str(), a.c_str(), st); case 14: return "mix(" + b + ", " + a + ", u.factor.w)"; case 15: return fmt("%s + %s * (1 - tex%d.w)", a.c_str(), b.c_str(), st); case 16: return "mix(" + b + ", " + a + ", cur.w)";
    case 18: return a + " + (" + a + ").w * " + b; case 19: return a + " * " + b + " + (" + a + ").w"; case 20: return "(1 - (" + a + ").w) * " + b + " + " + a; case 21: return "(1 - " + a + ") * " + b + " + (" + a + ").w";
    case 24: return "float4(saturate(4 * dot((" + a + ").xyz - 0.5f, (" + b + ").xyz - 0.5f)))"; case 25: return c + " + " + a + " * " + b; case 26: return "mix(" + b + ", " + a + ", " + c + ")";
    }
    return "cur";
}
string fixed_pixel(const FPKey &f, const PKey &k) {
    uint32_t sm = 0; for (int j = 0; j < 8 && f.s[j].cop > 1; j++) if (f.s[j].tex) sm |= 1 << j;
    string s = pixel_open(k, sm, k.tex, false); s += "  float4 cur = in.d0, tmp = 0; float2 bmp = 0; float bl = 1; (void)tmp; (void)bmp; (void)bl;\n";
    for (int j = 0; j < 8 && f.s[j].cop > 1; j++) {
        auto &t = f.s[j]; s += "  {\n";
        if (t.tex) { string c = fmt("in.t%d", j); if (k.proj[j]) c = fmt("(in.t%d / in.t%d.%c)", j, j, "xxyzw"[k.proj[j]]); s += fmt("  float4 c_ = %s; c_.xy += bmp; float4 tex%d = tx%d.sample(sm%d, c_.%s) * float4(bl, bl, bl, 1);\n", c.c_str(), j, j, j, k.tex[j] == 3 || k.tex[j] == 4 ? "xyz" : "xy"); } else s += fmt("  float4 tex%d = 1;\n", j);
        s += "  bmp = 0; bl = 1;\n";
        if (t.cop == 22 || t.cop == 23) { s += fmt("  bmp = u.bump[%d].xy * tex%d.x + u.bump[%d].zw * tex%d.y;%s\n  }\n", j, j, j, j, t.cop == 23 ? fmt(" bl = saturate(tex%d.z * u.lum[%d].x + u.lum[%d].y);", j, j, j).c_str() : ""); continue; }
        string rgb = combine(t.cop, arg(t.c1, j), arg(t.c2, j), arg(t.c0, j), j), al = t.aop <= 1 ? "cur" : combine(t.aop, arg(t.a1, j), arg(t.a2, j), arg(t.a0, j), j);
        if (t.cop == 24) al = rgb;
        s += "  float4 x_ = " + rgb + ", y_ = " + al + ";\n  " + (t.res == 5 ? "tmp" : "cur") + " = saturate(float4(x_.xyz, y_.w));\n  }\n";
    }
    s += "  float4 oC0 = cur;\n"; if (f.spec) s += "  oC0.xyz = saturate(oC0.xyz + in.d1.xyz);\n";
    return s + pixel_close(k, false);
}
