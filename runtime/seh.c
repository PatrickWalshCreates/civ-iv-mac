// SPDX-License-Identifier: GPL-3.0-or-later
// Structured exceptions. The handlers (the C runtime's, for C++ too) are guest code and do all the work; when one of them
// goes on somewhere else, the host's stack is put right by the next return (rt_ret_find).
#include "rt.h"

enum { NONCONTINUABLE = 1, UNWINDING = 2, EXIT_UNWIND = 4 };

static u32 make_context(Ctx *c, u32 at) {
    memset(M + at, 0, 0x2cc);
    w32(at, 0x10007);
    w32(at + 0x9c, c->r[7]); w32(at + 0xa0, c->r[6]); w32(at + 0xa4, c->r[3]); w32(at + 0xa8, c->r[2]);
    w32(at + 0xac, c->r[1]); w32(at + 0xb0, c->r[0]); w32(at + 0xb4, c->r[5]); w32(at + 0xb8, r32(c->r[4])); w32(at + 0xc4, c->r[4]);
    return at;
}
void raise_exception(Ctx *c, u32 code, u32 flags, u32 n, const u32 *args) {
    static int logged;
    if (code != 0xe06d7363 || env("CIV_THROW")) logf_("[exception] %08x from %s", code, where(r32(c->r[4])));
    else if (logged++ < 5) logf_("[exception] C++ exception from %s", where(r32(r32(c->fs + 0x18) ? c->r[4] : c->r[4])));
    u32 save = c->r[4], esp = (c->r[4] - 0x400) & ~15u, rec = esp + 0x2d0, ctx = esp;
    u32 v[15]; if (n > 15) n = 15;
    for (u32 k = 0; k < n; k++) v[k] = args[k];
    w32(rec, code); w32(rec + 4, flags & NONCONTINUABLE); w32(rec + 8, 0); w32(rec + 12, r32(save)); w32(rec + 16, n);
    for (u32 k = 0; k < n; k++) w32(rec + 20 + 4 * k, v[k]);
    make_context(c, ctx);
    c->r[4] = esp - 16;
    for (u32 f = r32(c->fs); f != 0xffffffff; f = r32(f)) {
        if (f < 0x10000 || f & 3) fatal("damaged exception chain: %08x", f);
        u32 h = r32(f + 4), dc = c->r[4] + 4;
        u32 r = guest_call(h, 4, rec, f, ctx, dc);        // does not come back if it handles the exception
        if (r == 0) { c->r[4] = save; return; }           // go on where it was raised
    }
    if (n >= 3 && code == 0xe06d7363 && v[2]) {           // name the type for the log
        u32 ct = r32(v[2] + 12), t = ct && r32(ct) ? r32(r32(ct + 4) + 4) : 0;
        if (t) logf_("[exception] type %s", S(t + 8));
    }
    c->r[4] = save;
    fatal("nothing handles exception %08x", code);
}
API(kernel32, RaiseException, 4) { raise_exception(c, a[0], a[1], a[2], P(a[3]) ? (u32 *)P(a[3]) : a); return 0; }

// RtlUnwind(target frame, address, record, value): calls the handlers of all frames inside the target
API(kernel32, RtlUnwind, 4) {
    u32 target = a[0], rec = a[2], value = a[3], save = c->r[4];
    u32 esp = (save - 0x400) & ~15u;
    if (!rec) { rec = esp + 0x2d0; memset(M + rec, 0, 80); w32(rec, 0xc0000027); }
    w32(rec + 4, r32(rec + 4) | UNWINDING | (target ? 0 : EXIT_UNWIND));
    make_context(c, esp);
    c->r[4] = esp - 16;
    while (r32(c->fs) != target && r32(c->fs) != 0xffffffff) {
        u32 f = r32(c->fs);
        guest_call(r32(f + 4), 4, rec, f, esp, c->r[4] + 4);
        if (r32(c->fs) == f) w32(c->fs, r32(f));
    }
    c->r[4] = save;
    return value;
}
