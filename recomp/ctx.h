// SPDX-License-Identifier: GPL-3.0-or-later
// The state of a guest thread. Offsets are used by generated code (x86a64.cpp) and rt.S: change them together.
#pragma once
#ifndef __ASSEMBLER__
#include <stdint.h>
typedef struct Ctx {
    uint64_t zero[2];      //   0  x29 points here: a debugger's frame chain ends
    uint32_t r[8];         //  16  eax ecx edx ebx esp ebp esi edi, while host code runs
    uint32_t fs;           //  48  the thread information block
    uint16_t fcw, fsw;     //  52
    uint32_t df;           //  56  direction flag
    uint32_t tid;          //  60
    uint64_t T;            //  64  table: guest address -> host code
    double *fp;            //  72  x87 top of stack, while host code runs
    uint8_t *M;            //  80  guest memory
    uint64_t *seg;         //  88  host sp of the innermost call from guest to host code
    uint64_t nzcv, pf;     //  96  flags kept over a helper
    uint64_t scratch[4];   // 112
    void *thread;          // 144
    uint32_t in_call;      // 152
    uint32_t lasterr;      // 156
    uint32_t last_api;     // 160
    uint32_t mxcsr;        // 164
    uint32_t pad[6];
    uint8_t xmm[128];      // 192  xmm0-7 over a helper
    double fpstack[4096];
} Ctx;
#endif
#define CTX_R 16
#define CTX_FS 48
#define CTX_FCW 52
#define CTX_FSW 54
#define CTX_DF 56
#define CTX_T 64
#define CTX_FP 72
#define CTX_M 80
#define CTX_SEG 88
#define CTX_NZCV 96
#define CTX_PF 104
#define CTX_MXCSR 164
#define CTX_XMM 192
