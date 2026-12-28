// SPDX-License-Identifier: GPL-3.0-or-later
// What interp.cpp needs from the rest of the runtime, for mmx_test.cpp
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
uint8_t *M;
__attribute__((constructor)) static void begin(void) { M = mmap(0, 1ull << 33, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, -1, 0); M = (uint8_t *)(((uintptr_t)M + 0xffffffffull) & ~0xffffffffull); }
