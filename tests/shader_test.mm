// SPDX-License-Identifier: GPL-3.0-or-later
// Finds the compiled shaders in the files given, translates each and has Metal compile it. Then a few fixed-function states.
#import <Metal/Metal.h>
#include "../runtime/shader.h"
#include <atomic>
#include <set>
int main(int argc, char **argv) {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice(); std::set<std::string> seen; std::vector<std::string> src;
    int bad = 0, vs = 0, ps = 0;
    for (int k = 1; k < argc; k++) {
        NSData *d = [NSData dataWithContentsOfFile:@(argv[k])]; const uint8_t *b = (const uint8_t *)d.bytes; std::vector<uint32_t> w(d.length / 4 + 70000, 0xffff); memcpy(w.data(), b, d.length & ~3ul); 
        for (size_t i = 0; i < d.length / 4; i++) {
            uint32_t v = w[i], h = v >> 16; if ((h != 0xfffe && h != 0xffff) || (v & 0xffff) < 0x101 || (v & 0xffff) > 0x300 || (v & 255) > 4 || (i > 2 && w[i - 3] == 0x42415443)) continue;
            ShaderInfo s = shader_scan(&w[i]); if (!s.ok || !seen.insert(std::string((char *)&w[i], s.words * 4)).second) continue;
            std::string t; if (s.pixel) { PKey p = {}; p.alpha = 5; p.fog = 1; t = shader_pixel(&w[i], s, p); ps++; } else { VKey q = {}; t = shader_vertex(&w[i], s, q); vs++; }
            if (t.empty()) { bad++; printf("%s +%zx: not translated\n", argv[k], i * 4); } else src.push_back(t);
        }
    }
    int own = (int)src.size();
    for (int j = 0; j < 200; j++) {
        FVKey f = {}; f.normal = j & 1; f.diffuse = j >> 1 & 1; f.lighting = j >> 2 & 1; f.fog = j >> 3 & 3; f.light[0] = j % 4; f.spec_on = j >> 5 & 1; f.local = 1; f.normalize = 1; f.blend = j % 5 == 0 ? 3 : 0; f.texcoords = 2; f.in[0] = 2; f.in[1] = 3; f.index[1] = 1; f.gen[2] = j % 5; f.count[2] = j % 5 ? 3 : 0; f.count[0] = j % 3; f.clip = j % 7 == 0; f.points = j % 11 == 0; f.pscale = 1; src.push_back(fixed_vertex(f));
        FPKey p = {}; PKey k = {}; for (int t = 0; t < 3; t++) { auto &s = p.s[t]; s.cop = 2 + (j + t * 5) % 25; if (s.cop == 17) s.cop = 4; s.c1 = 2; s.c2 = 1 | (j % 3 == 0 ? 16 : 0); s.c0 = 3; s.aop = 2 + j % 10; s.a1 = 2; s.a2 = 0 | (j & 1 ? 32 : 0); s.res = j % 9 == 0 ? 5 : 1; s.tex = t != 1; } k.alpha = j % 8; k.fog = j % 5; k.tex[2] = j % 3 + 2; k.proj[0] = j % 4 ? 0 : 3; src.push_back(fixed_pixel(p, k));
    }
    static std::atomic<int> fail{0};
    dispatch_apply(src.size(), dispatch_get_global_queue(0, 0), ^(size_t i) { @autoreleasepool {
        NSError *e = nil; MTLCompileOptions *o = [MTLCompileOptions new]; o.languageVersion = MTLLanguageVersion3_0; o.preserveInvariance = YES;
        id<MTLLibrary> l = [dev newLibraryWithSource:@(src[i].c_str()) options:o error:&e];
        if (!l && fail++ < 3) { NSString *m = e.localizedDescription; printf("---- %zu\n%s\n%s\n", i, m.UTF8String, src[i].substr(src[i].find("struct FI")).c_str()); }
    } });
    printf("%d vertex and %d pixel shaders, %d not translated; %zu texts, %d fail to compile\n", vs, ps, bad, src.size(), fail.load()); (void)own;
    return bad || fail;
}
