// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// What a compiled shader says about itself
struct ShaderInfo {
    int major = 0, minor = 0; bool pixel = false; unsigned words = 0;
    struct In { uint8_t usage, index, reg; }; std::vector<In> in;      // vertex inputs
    struct Io { uint8_t usage, index, reg, mask; }; std::vector<Io> io;  // version 3: what a vertex shader puts out, a pixel shader takes in
    int nconst = 0; bool relative = false;                             // constants used
    struct Def { int reg; float v[4]; }; std::vector<Def> defs;
    struct DefI { int reg; int v[4]; }; std::vector<DefI> defi; std::vector<std::pair<int, bool>> defb;
    uint16_t samplers = 0; uint8_t type[16] = {};                      // 2: 2D, 3: cube, 4: volume; 0: as the texture is
    bool writes_fog = false, writes_psize = false, writes_depth = false, ok = false;
};
ShaderInfo shader_scan(const uint32_t *code);

// Everything beside the bytecode that changes the text of a shader. Plain bytes: compared and hashed as such.
struct VKey { uint32_t sint, uint_; uint8_t clip, points, pad[2]; };
struct PKey { uint8_t alpha, fog, fog_w, points; uint8_t tex[16]; uint8_t proj[8]; uint8_t depth_only, pad[3]; };   // fog: 0 none, 1 from the vertex, 2 exp, 3 exp2, 4 linear
struct FVKey {                                                          // fixed-function vertices
    uint8_t rhw, normal, diffuse, specular, psize, lighting, spec_on, local, normalize, src_d, src_a, src_s, src_e, fog, range, blend, points, clip, texcoords, pscale;
    uint8_t light[8];                                                   // 0 off, 1 point, 2 spot, 3 directional
    uint8_t in[8], index[8], gen[8], count[8];                          // components of the coordinates that come in; stage: set, generated, D3DTTFF count
};
struct FPKey { struct { uint8_t cop, c0, c1, c2, aop, a0, a1, a2, res, tex, pad[2]; } s[8]; uint8_t spec, pad[3]; };

std::string shader_vertex(const uint32_t *code, const ShaderInfo &, const VKey &);
std::string shader_pixel(const uint32_t *code, const ShaderInfo &, const PKey &);
std::string fixed_vertex(const FVKey &);
std::string fixed_pixel(const FPKey &, const PKey &);

// Uniforms, as the shaders see them
struct Light { float pos[4], dir[4], diffuse[4], specular[4], ambient[4], att[4], spot[4]; };   // att: constant, linear, quadratic, range; spot: cos theta/2, cos phi/2, falloff
struct VUni { float half[4]; float plane[6][4]; int32_t i[16][4]; float fog[4]; float psize[4]; uint32_t b; uint32_t pad[3]; };  // half: 1/w, -1/h; fog: start, 1/(end-start), density
struct FVUni { float wv[4][16], nrm[3][4], proj[16], tex[8][16]; float ambient[4], md[4], ma[4], ms[4], me[4]; float vp[4]; float scale[4]; Light light[8]; };
struct PUni { float fogcolor[4]; float fog[4]; float ref[4]; float factor[4]; float bump[8][4]; float lum[8][4]; int32_t i[16][4]; uint32_t b; uint32_t pad[3]; };
