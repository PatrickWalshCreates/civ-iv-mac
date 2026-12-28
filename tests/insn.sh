#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Compares translated instructions with Rosetta's. Needs Homebrew's lld (lld-link) and Rosetta.
set -euo pipefail
cd "$(dirname "$0")/.."; W=work/test; mkdir -p $W work/bin
python3 tests/insn_gen.py $W
xcrun clang -target i386-pc-windows-msvc -c $W/x86.s -o $W/x86.obj
lld-link /dll /noentry /safeseh:no /nodefaultlib /def:$W/x86.def /base:0x10000000 /out:$W/x86.dll $W/x86.obj >/dev/null
clang -arch x86_64 -DX64 -I$W -O1 -w tests/insn_test.c $W/x64.s -Wl,-pagezero_size,0x1000 -o $W/ref
clang++ -std=c++17 -O2 -w recomp/x86a64.cpp -o work/bin/x86a64
$W/ref $W/ref.bin
work/bin/x86a64 $W/x86.dll test 0 $W/test 1
clang++ -arch arm64 -std=c++20 -O1 -w -c runtime/interp.cpp -o $W/interp.o
clang -arch arm64 -g -O1 -w -Wl,-undefined,dynamic_lookup -I$W -Iruntime $W/interp.o tests/insn_test.c runtime/{core,seh,x87}.c runtime/rt.S $W/test_0.s $W/test_table.s -o $W/ours
$W/ours $W/ref.bin $W
