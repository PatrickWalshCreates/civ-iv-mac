#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Compares the MMX of code written at run time (interp.cpp) with Rosetta's.
set -euo pipefail
cd "$(dirname "$0")/.."; W=work/test; mkdir -p $W
clang++ -arch x86_64 -std=c++20 -O1 -w tests/mmx_test.cpp -o $W/mmx_ref
clang -arch arm64 -c tests/mmx_stub.c -o $W/mmx_stub.o
clang++ -arch arm64 -std=c++20 -O1 -w -Wl,-undefined,dynamic_lookup tests/mmx_test.cpp $W/mmx_stub.o -o $W/mmx_ours
$W/mmx_ref > $W/mmx_ref.txt; $W/mmx_ours > $W/mmx_ours.txt
echo "$(wc -l < $W/mmx_ref.txt) instructions, $(diff $W/mmx_ref.txt $W/mmx_ours.txt | grep -c '^>') different"
