// SPDX-License-Identifier: GPL-3.0-or-later
// What generated code (recomp/x86a64.cpp) branches to. Register use: see there.
//
// The host stack while guest code runs holds one 16-byte entry per guest call: the host return address and esp (as a host
// address) on entry, where the guest return address lies. Between two stretches of guest code lie C frames. A stretch begins
// with an entry whose second word is 0 and whose first is Ctx.seg at that time: the sp at which the stretch before called C.
#include "../recomp/ctx.h"
    .section __TEXT,__text,regular,pure_instructions
    .p2align 4

.macro FN name
    .globl \name
    .private_extern \name
    .p2align 2
\name:
.endm

FN _rt_base
FN _rt_icall                            // call w17; the return address is already on the guest's stack
    ldr x16, [x29, #CTX_T]
    ldr w16, [x16, w17, uxtw #2]
    adr x9, _rt_base
    cbz w16, 1f
    add x16, x9, w16, sxtw
    br x16
1:  stp x30, x23, [sp, #-16]!
    b 2f
FN _rt_ijmp                             // jmp w17
    ldr x16, [x29, #CTX_T]
    ldr w16, [x16, w17, uxtw #2]
    adr x9, _rt_base
    cbz w16, 2f
    add x16, x9, w16, sxtw
    add x16, x16, #4
    br x16
2:  // nothing translated there
FN _rt_miss
    b _rt_thunk_body

FN _rt_thunk                            // entry of every host function; w17 is its guest address
    stp x30, x23, [sp, #-16]!
FN _rt_thunk_body
FN _rt_hook
    stp w19, w20, [x29, #CTX_R]
    stp w21, w22, [x29, #CTX_R+8]
    stp w23, w24, [x29, #CTX_R+16]
    stp w25, w26, [x29, #CTX_R+24]
    str x27, [x29, #CTX_FP]
    ldr x9, [x29, #CTX_SEG]
    mov x10, sp
    str x10, [x29, #CTX_SEG]
    stp x9, xzr, [sp, #-16]!
    mov x0, x29
    mov w1, w17
    bl _rt_host
    ldp x9, xzr, [sp], #16
    str x9, [x29, #CTX_SEG]
    ldp w19, w20, [x29, #CTX_R]
    ldp w21, w22, [x29, #CTX_R+8]
    ldp w23, w24, [x29, #CTX_R+16]
    ldp w25, w26, [x29, #CTX_R+24]
    ldr x27, [x29, #CTX_FP]
    orr x23, x28, x23
    ldp x30, x9, [sp], #16
    ret

FN _rt_spy                              // tests: the driver's "spy" puts this in the place of a function; w17: which
    stp x30, x23, [sp, #-16]!           // as every function starts; a guest jmp enters after this
    sub sp, sp, #208
    stp x30, x17, [sp]
    stp x0, x1, [sp, #16]
    stp x2, x3, [sp, #32]
    stp x4, x5, [sp, #48]
    stp x6, x7, [sp, #64]
    stp x8, x10, [sp, #80]
    stp x11, x12, [sp, #96]
    stp x13, x14, [sp, #112]
    mrs x9, nzcv
    stp x15, x9, [sp, #128]
    stp d0, d1, [sp, #144]
    stp d2, d3, [sp, #160]
    stp w19, w20, [sp, #176]
    stp w21, w22, [sp, #184]
    stp w25, w26, [sp, #192]
    mov w0, w17
    add x1, sp, #176
    mov x2, x23
    bl _drive_spy
    mov x16, x0
    ldp x15, x9, [sp, #128]
    msr nzcv, x9
    ldp d0, d1, [sp, #144]
    ldp d2, d3, [sp, #160]
    ldp x13, x14, [sp, #112]
    ldp x11, x12, [sp, #96]
    ldp x8, x10, [sp, #80]
    ldp x6, x7, [sp, #64]
    ldp x4, x5, [sp, #48]
    ldp x2, x3, [sp, #32]
    ldp x0, x1, [sp, #16]
    ldp x30, x17, [sp]
    add sp, sp, #208
    add x16, x16, #4
    br x16

FN _rt_ret_far                          // a guest ret whose esp is not that of the innermost entry (already popped); w10: bytes to pop
    ldr w8, [x23]                       // back to the same call with another esp (SEH epilogs, alloca): nothing to look for
    ldp w9, w11, [x30, #-16]
    ubfx w12, w9, #5, #16
    ubfx w11, w11, #5, #16
    orr w12, w12, w11, lsl #16
    cmp w12, w8
    b.ne 1f
    add x23, x23, #4
    add x23, x23, x10
    ret
1:  sub sp, sp, #16
    str w10, [x29, #112]
    mov x0, x29
    mov x1, sp
    mov x2, x23
    bl _rt_ret_find                     // -> x0: sp, x1: where to go on
    ldr w10, [x29, #112]
    add x23, x23, #4
    add x23, x23, x10
    mov sp, x0
    br x1

FN _rt_trap                             // w17: address of the instruction
    stp x30, xzr, [sp, #-16]!
    stp w19, w20, [x29, #CTX_R]
    stp w21, w22, [x29, #CTX_R+8]
    stp w23, w24, [x29, #CTX_R+16]
    stp w25, w26, [x29, #CTX_R+24]
    str x27, [x29, #CTX_FP]
    mov x0, x29
    mov w1, w17
    bl _rt_trap_c
    ldp x30, xzr, [sp], #16
    ret
FN _rt_div0
    b _rt_trap

// uint32_t rt_enter(Ctx *, uint32_t addr): runs guest code; esp points to the magic return address
FN _rt_enter
    stp x29, x30, [sp, #-176]!
    stp d8, d9, [sp, #112]
    stp d10, d11, [sp, #128]
    stp d12, d13, [sp, #144]
    stp d14, d15, [sp, #160]
    stp x19, x20, [sp, #16]
    stp x21, x22, [sp, #32]
    stp x23, x24, [sp, #48]
    stp x25, x26, [sp, #64]
    stp x27, x28, [sp, #80]
    mov x29, x0
    ldr x9, [x29, #CTX_SEG]
    stp x9, xzr, [sp, #-16]!
    mov w17, w1
    ldr x28, [x29, #CTX_M]
    ldp w19, w20, [x29, #CTX_R]
    ldp w21, w22, [x29, #CTX_R+8]
    ldp w23, w24, [x29, #CTX_R+16]
    ldp w25, w26, [x29, #CTX_R+24]
    ldr x27, [x29, #CTX_FP]
    orr x23, x28, x23
    bl _rt_icall
FN _rt_enter_ret
    ldp x9, xzr, [sp], #16
    str x9, [x29, #CTX_SEG]
    stp w19, w20, [x29, #CTX_R]
    stp w21, w22, [x29, #CTX_R+8]
    stp w23, w24, [x29, #CTX_R+16]
    stp w25, w26, [x29, #CTX_R+24]
    str x27, [x29, #CTX_FP]
    mov w0, w19
    ldp x19, x20, [sp, #16]
    ldp x21, x22, [sp, #32]
    ldp x23, x24, [sp, #48]
    ldp x25, x26, [sp, #64]
    ldp x27, x28, [sp, #80]
    ldp d8, d9, [sp, #112]
    ldp d10, d11, [sp, #128]
    ldp d12, d13, [sp, #144]
    ldp d14, d15, [sp, #160]
    ldp x29, x30, [sp], #176
    ret

// ---- d0 to an integer in x8, rounded as the x87 control word says. NZCV and all but x8-x10, d1 stay.
.macro ROUND
    ldrh w9, [x29, #CTX_FCW]
    ubfx w9, w9, #10, #2
    cbnz w9, 1f
    frintn d1, d0
    b 4f
1:  tbz w9, #0, 2f
    tbz w9, #1, 3f
    frintz d1, d0
    b 4f
2:  frintp d1, d0
    b 4f
3:  frintm d1, d0
4:
.endm
.macro ISNUM bad                        // infinity and not a number
    fmov x9, d0
    ubfx x9, x9, #52, #11
    eor w9, w9, #0x7ff
    cbz w9, \bad
.endm
FN _rt_fist32
    ROUND
    ISNUM 9f
    fcvtzs x8, d1
    sub x9, x8, w8, sxtw
    cbnz x9, 9f
    ret
9:  mov w8, #0x80000000
    ret
FN _rt_fist16
    ROUND
    ISNUM 9f
    fcvtzs x8, d1
    sub x9, x8, w8, sxth
    cbnz x9, 9f
    ret
9:  mov w8, #0x8000
    ret
FN _rt_fist64
    ROUND
    ISNUM 9f
    fcvtzs x8, d1
    ret
9:  mov x8, #0x8000000000000000
    ret
FN _rt_frndint
    ROUND
    fmov d0, d1
    ret

// ---- string instructions. movs and stos keep the flags; all keep x15 and d16-d31.
.macro REPMOVS n, sh, ld, st
FN _rt_rep_movs\n
    cbz w20, 9f
    ldr w8, [x29, #CTX_DF]
    add x9, x28, x25
    add x10, x28, x26
    lsl w11, w20, #\sh
    cbnz w8, 6f
    add w25, w25, w11
    add w26, w26, w11
    sub x12, x10, x9
    lsr x13, x12, #5
    cbz x13, 5f                         // overlapping closely, upwards: one at a time, as the CPU does
1:  subs_free x13, x11, #32
    tbnz x13, #63, 2f
    ldp q0, q1, [x9], #32
    stp q0, q1, [x10], #32
    mov x11, x13
    b 1b
2:  tbz w11, #4, 3f
    ldr q0, [x9], #16
    str q0, [x10], #16
3:  tbz w11, #3, 3f
    ldr x8, [x9], #8
    str x8, [x10], #8
3:  tbz w11, #2, 3f
    ldr w8, [x9], #4
    str w8, [x10], #4
3:  tbz w11, #1, 3f
    ldrh w8, [x9], #2
    strh w8, [x10], #2
3:  tbz w11, #0, 4f
    ldrb w8, [x9]
    strb w8, [x10]
4:  mov w20, #0
9:  ret
5:  \ld w8, [x9], #\n
    \st w8, [x10], #\n
    sub w20, w20, #1
    cbnz w20, 5b
    ret
6:  sub w25, w25, w11
    sub w26, w26, w11
7:  \ld w8, [x9], #-\n
    \st w8, [x10], #-\n
    sub w20, w20, #1
    cbnz w20, 7b
    ret
.endm
.macro subs_free d, a, b
    sub \d, \a, \b
.endm
    REPMOVS 1, 0, ldrb, strb
    REPMOVS 2, 1, ldrh, strh
    REPMOVS 4, 2, ldr, str

.macro REPSTOS n, sh, st, v
FN _rt_rep_stos\n
    cbz w20, 9f
    ldr w8, [x29, #CTX_DF]
    add x10, x28, x26
    lsl w11, w20, #\sh
    cbnz w8, 6f
    add w26, w26, w11
    dup v0.\v, w19
1:  sub x13, x11, #32
    tbnz x13, #63, 2f
    stp q0, q0, [x10], #32
    mov x11, x13
    b 1b
2:  tbz w11, #4, 3f
    str q0, [x10], #16
3:  tbz w11, #3, 3f
    str d0, [x10], #8
3:  tbz w11, #2, 3f
    str s0, [x10], #4
3:  tbz w11, #1, 3f
    str h0, [x10], #2
3:  tbz w11, #0, 4f
    str b0, [x10]
4:  mov w20, #0
9:  ret
6:  sub w26, w26, w11
7:  \st w19, [x10], #-\n
    sub w20, w20, #1
    cbnz w20, 7b
    ret
.endm
    REPSTOS 1, 0, strb, 16b
    REPSTOS 2, 1, strh, 8h
    REPSTOS 4, 2, str, 4s

.macro REPLODS n, sh, ld
FN _rt_rep_lods\n                       // no compiler writes this
    brk #1
.endm
    REPLODS 1
    REPLODS 2
    REPLODS 4

// compares set the flags as the last comparison did, or leave them if ecx is 0
.macro STEP n, sh
    ldr w12, [x29, #CTX_DF]
    mov w11, #\n
    sub w12, w11, w12, lsl #(\sh+1)
.endm
.macro FLAGS bits
    lsl w10, w8, #(32-\bits)
    cmp w10, w9, lsl #(32-\bits)
    sub w15, w8, w9
.endm
.macro CMPS n, sh, ld
FN _rt_cmps\n
    STEP \n, \sh
    \ld w8, [x28, x25]
    \ld w9, [x28, x26]
    add w25, w25, w12
    add w26, w26, w12
    FLAGS (\n*8)
    ret
FN _rt_repe_cmps\n
    cbz w20, 9f
    STEP \n, \sh
1:  \ld w8, [x28, x25]
    \ld w9, [x28, x26]
    add w25, w25, w12
    add w26, w26, w12
    sub w20, w20, #1
    cmp w8, w9
    ccmp w20, #0, #4, eq
    b.ne 1b
    FLAGS (\n*8)
9:  ret
FN _rt_repne_cmps\n
    cbz w20, 9f
    STEP \n, \sh
1:  \ld w8, [x28, x25]
    \ld w9, [x28, x26]
    add w25, w25, w12
    add w26, w26, w12
    sub w20, w20, #1
    cmp w8, w9
    ccmp w20, #0, #4, ne
    b.ne 1b
    FLAGS (\n*8)
9:  ret
FN _rt_scas\n
    STEP \n, \sh
    mov w8, w19
    \ld w9, [x28, x26]
    add w26, w26, w12
    FLAGS (\n*8)
    ret
FN _rt_repe_scas\n
    cbz w20, 9f
    STEP \n, \sh
    ubfx x8, x19, #0, #(\n*8)
1:  \ld w9, [x28, x26]
    add w26, w26, w12
    sub w20, w20, #1
    cmp w8, w9
    ccmp w20, #0, #4, eq
    b.ne 1b
    FLAGS (\n*8)
9:  ret
FN _rt_repne_scas\n
    cbz w20, 9f
    STEP \n, \sh
    ubfx x8, x19, #0, #(\n*8)
1:  \ld w9, [x28, x26]
    add w26, w26, w12
    sub w20, w20, #1
    cmp w8, w9
    ccmp w20, #0, #4, ne
    b.ne 1b
    FLAGS (\n*8)
9:  ret
.endm
    CMPS 1, 0, ldrb
    CMPS 2, 1, ldrh
    CMPS 4, 2, ldr

// ---- x87 functions in C (x87.c): void c_name(Ctx *, uint32_t address)
.macro CHELP name
FN _rt_\name
    stp x30, xzr, [sp, #-16]!
    str x27, [x29, #CTX_FP]
    mov x0, x29
    bl _c_\name
    ldr x27, [x29, #CTX_FP]
    ldp x30, xzr, [sp], #16
    ret
.endm
    CHELP fxam
    CHELP f2xm1
    CHELP fyl2x
    CHELP fyl2xp1
    CHELP fptan
    CHELP fpatan
    CHELP fxtract
    CHELP fprem
    CHELP fprem1
    CHELP fsincos
    CHELP fscale
    CHELP fsin
    CHELP fcos
    CHELP fninit
    CHELP fld80
    CHELP fstp80
    CHELP fldenv
    CHELP fnstenv
    CHELP frstor
    CHELP fnsave
FN _rt_cpuid
    stp x30, xzr, [sp, #-16]!
    stp w19, w20, [x29, #CTX_R]
    mov x0, x29
    mov w1, w17
    bl _c_cpuid
    ldp w19, w20, [x29, #CTX_R]
    ldp w21, w22, [x29, #CTX_R+8]
    ldp x30, xzr, [sp], #16
    ret
