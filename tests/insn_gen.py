# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of single instructions: writes the same cases as 32-bit code (a DLL for the translator) and as 64-bit code (run by
Rosetta, the reference). Usage: insn_gen.py <folder>"""
import sys, os
C, P, Z, S, O = 1, 4, 0x40, 0x80, 0x800
ALL = C | P | Z | S | O
cases = []      # (text, mask of flags that are defined)
def t(s, m=ALL): cases.append((s, m))
R = {4: ['eax', 'ebx', 'edx'], 2: ['ax', 'bx', 'dx'], 1: ['al', 'bh', 'dl', 'ah']}
PT = {4: 'dword', 2: 'word', 1: 'byte'}
IMMS = {4: [0, 1, 5, 0x7f, 0xffffffff, 0x80000000, 0x12345678, 0xff00], 2: [1, 0xffff, 0x8000, 0x1234], 1: [1, 0x7f, 0x80, 0xff, 0x41]}
for z in (4, 2, 1):
    a, b = R[z][0], R[z][1]
    m = f'{PT[z]} ptr [SI+8]'
    for op in 'add or adc sbb and sub xor cmp test'.split():
        f = ALL
        t(f'{op} {a}, {b}', f); t(f'{op} {b}, {b}', f); t(f'{op} {m}, {b}', f)
        if op != 'test': t(f'{op} {b}, {m}', f)
        for v in IMMS[z]: t(f'{op} {R[z][2]}, {v}', f); t(f'{op} {m}, {v}', f)
    for op in 'inc dec neg not'.split(): t(f'{op} {R[z][-1]}'); t(f'{op} {m}')
    for op in 'shl shr sar rol ror rcl rcr'.split():
        n1 = ALL
        rot = op in ('rol', 'ror', 'rcl', 'rcr')
        for n in (1, 3, 7) + ((15,) if z > 1 else ()) + ((16, 31) if z == 4 else ()):
            # overflow is only defined for one bit, and compilers never read it
            t(f'{op} {b}, {n}', ALL & ~O); t(f'{op} {m}, {n}', ALL & ~O)
        if not op.startswith('rc'): t(f'{op} {b}, cl', 0 if True else n1); t(f'{op} {m}, cl', 0)
    for op in ('mul', 'imul'): t(f'{op} {b}', C | O); t(f'{op} {m}', C | O)
    t(f'xchg {a}, {b}'); t(f'xchg {m}, {b}'); t(f'xadd {b}, {R[z][2]}'); t(f'xadd {m}, {b}')
    t(f'mov {m}, {b}'); t(f'mov {b}, {m}'); t(f'mov {m}, 0'); t(f'mov {m}, 100')
for a in ('eax', 'dx'):
    for b in ('bl', 'bh', 'byte ptr [SI+3]') + (('cx', 'word ptr [SI+5]') if a == 'eax' else ()): t(f'movzx {a}, {b}'); t(f'movsx {a}, {b}')
t('imul eax, ebx', C | O); t('imul edx, dword ptr [SI+4]', C | O); t('imul eax, ebx, 12345', C | O); t('imul ax, bx, -3', C | O); t('imul ebx, dword ptr [SI], 7', C | O)
for n in (1, 8, 31): t(f'shld eax, ebx, {n}', C | P | Z | S); t(f'shrd eax, ebx, {n}', C | P | Z | S); t(f'shrd dword ptr [SI], edx, {n}', C | P | Z | S)
t('shld eax, edx, cl', 0); t('shrd eax, edx, cl', 0); t('shld dword ptr [SI], edx, cl', 0)
for op in 'bt bts btr btc'.split(): t(f'{op} eax, ebx', C); t(f'{op} dword ptr [SI], 13', C); t(f'{op} edx, 31', C)
t('and ebx, 63\nbts dword ptr [SI], ebx', C); t('bsf eax, ebx', Z); t('bsr eax, dword ptr [SI]', Z)
t('bswap ebx'); t('cwde'); t('cdq'); t('cwd'); t('cbw'); t('clc'); t('stc'); t('cmc'); t('lahf'); t('sahf', ALL)
t('or ebx, 1\nxor edx, edx\ndiv ebx', 0); t('or ebx, 1\nmov eax, 77777\ncdq\nidiv ebx', 0); t('or bl, 1\nmovzx eax, al\ndiv bl', 0); t('or bl, 3\nmovsx ax, al\nidiv bl', 0)
t('or bx, 1\nxor edx, edx\ndiv bx', 0); t('cmpxchg dword ptr [SI], edx', Z); t('lea eax, [rbx+rdx*4+0x12345]'); t('lea dx, [rbx+rdx-7]')
for c in 'o no b ae e ne be a s ns p np l ge le g'.split():
    t(f'set{c} al'); t(f'j{c} 1f\nadd ebx, 77\n1: nop', 0)
    if c not in 'p np': t(f'cmov{c} eax, ebx')
    for z in (4, 2, 1): t(f'cmp {R[z][0]}, {R[z][1]}\nset{c} dl\nmovzx edx, dl', 0)
    if c != 'o' and c != 'no': t(f'test bl, 0x44\nset{c} al', 0)
    t(f'add eax, ebx\nset{c} dl', 0); t(f'inc eax\nset{c} dl', 0)
for z, s in ((1, 'b'), (2, 'w'), (4, 'd')):
    a = R[z][0]
    for n in (0, 1, 5, 23, 64): # DI = SI + 256
        for d in ('cld', 'std'):
            t(f'mov ecx, {n}\nadd SI, 512\nmov DI, SI\nadd DI, 1024\n{d}\nrep movs{s}\ncld\nsub DI, SI'); t(f'mov ecx, {n}\nmov DI, SI\nadd DI, 600\n{d}\nrep stos{s}\ncld\nsub DI, SI')
    t(f'mov ecx, 40\nmov DI, SI\nadd DI, {z}\ncld\nrep movs{s}\nsub DI, SI')           # overlapping: spreads the first
    for n in (0, 1, 30):
        t(f'mov ecx, {n}\nmov DI, SI\nadd DI, 2048\ncld\nrepe cmps{s}\nsub DI, SI'); t(f'mov ecx, {n}\nmov DI, SI\ncld\nrepne scas{s}\nsub DI, SI'); t(f'mov ecx, {n}\nmov DI, SI\nmov eax, 0\nrepe scas{s}\nsub DI, SI')
    t(f'mov DI, SI\nadd DI, 40\nmovs{s}\nstos{s}\nlods{s}\nsub DI, SI'); t(f'mov DI, SI\nadd DI, 40\ncmps{s}\nsub DI, SI', 0)
# x87: doubles at [SI+64], [SI+72], [SI+80]; floats at [SI+88]; the result is stored as double (and the status word in bx)
A, B, D, F4 = 'qword ptr [SI+64]', 'qword ptr [SI+72]', 'qword ptr [SI+80]', 'dword ptr [SI+88]'
OUT = f'\nfstp {D}'
for op in 'fadd fsub fsubr fmul fdiv fdivr'.split():
    t(f'fld {A}\n{op} {B}{OUT}', 0); t(f'fld {A}\n{op} {F4}{OUT}', 0); t(f'fld {A}\nfi{op[1:]} word ptr [SI+4]{OUT}', 0); t(f'fld {A}\nfi{op[1:]} dword ptr [SI+4]{OUT}', 0)
    t(f'fld {A}\nfld {B}\n{op} st(0), st(1){OUT}\nfstp st(0)', 0); t(f'fld {A}\nfld {B}\n{op} st(1), st(0)\nfstp st(0){OUT}', 0); t(f'fld {A}\nfld {B}\n{op}p st(1), st(0){OUT}', 0)
for s in ('fcomp qword ptr [SI+72]', 'fcomp dword ptr [SI+88]'): t(f'fld {A}\n{s}\nfnstsw ax\nand eax, 0x4500', 0); t(f'fld {A}\n{s}\nfnstsw ax\ntest ah, 0x41\nmov eax, 0\nsetne al\nsetp ah', 0)
t(f'fld {A}\nfld {A}\nfucompp\nfnstsw ax\nand eax, 0x4500', 0); t(f'fld {B}\nfld {A}\nfcompp\nfnstsw ax\nand eax, 0x4500', 0); t(f'fld {A}\nftst\nfnstsw ax\nand eax, 0x4500\nfstp st(0)', 0)
t(f'fld {B}\nfld {A}\nfcomip st, st(1)\nmov eax,0\nseta al\nsetb ah\nfstp st(0)', 0)
for s in 'fchs fabs fsqrt frndint'.split(): t(f'fld {A}\n{s}{OUT}', 0)
for rc in (0, 1, 2, 3):
    cw = f'mov word ptr [SI+96], {0x37f | rc << 10}\nfldcw word ptr [SI+96]\n'; back = '\nmov word ptr [SI+96], 0x37f\nfldcw word ptr [SI+96]'
    for z in ('word', 'dword', 'qword'): t(f'{cw}fld {F4}\nfistp {z} ptr [SI+80]{back}', 0)
    t(f'{cw}fld {F4}\nfrndint{OUT}{back}', 0)
t(f'fild word ptr [SI]\nfild dword ptr [SI]\nfild qword ptr [SI]\nfstp {D}\nfaddp st(1), st(0)\nfstp {B}', 0)
t(f'fld {A}\nfld {B}\nfxch st(1)\nfstp {D}\nfstp {A}', 0); t(f'fld1\nfldz\nfldpi\nfld {A}\nfxch st(3)\nfstp {D}\nfstp {B}\nfstp st(0)\nfstp st(0)', 0)
t(f'fld {A}\nfst {F4}\nfstp {D}', 0); t(f'fld {A}\nfstp tbyte ptr [SI+100]\nfld tbyte ptr [SI+100]{OUT}', 0); t(f'fldl2e\nfldln2\nfaddp st(1), st(0)\nfldlg2\nfmulp st(1), st(0){OUT}', 0)
t(f'fld {A}\nfld {B}\ncall 2f\njmp 3f\n2: fmulp st(1), st(0)\nret\n3: fadd {A}{OUT}', 0)                       # x87 values passed to a function

def body(k, s, wide):
    s = s.replace('SI', 'rsi' if wide else 'esi').replace('DI', 'rdi' if wide else 'edi')
    if not wide: s = s.replace('rbx', 'ebx').replace('rdx', 'edx')
    q = 'q' if wide else 'd'
    n = lambda r: ('r' if wide else 'e') + r
    st = lambda o: f'[{0x50000000 + o}]'
    save = ['rbx', 'rbp', 'rsi', 'rdi', 'r12', 'r13'] if wide else ['ebx', 'ebp', 'esi', 'edi']
    out = [f'{"_" if 1 else ""}t{k}:'] + ['push ' + r for r in save]
    for j, r in enumerate(('eax', 'ecx', 'edx', 'ebx')): out.append(f'mov {r}, dword ptr {st(4 * j)}')
    if wide: out += [f'mov r12d, dword ptr {st(16)}', 'push r12']
    else: out.append(f'push dword ptr {st(16)}')
    out += ['popf' + q, f'mov {n("si")}, 0x50001000', s, 'pushf' + q]
    out += [f'mov dword ptr {st(0)}, eax', f'mov dword ptr {st(4)}, ecx', f'mov dword ptr {st(8)}, edx', f'mov dword ptr {st(12)}, ebx', f'mov dword ptr {st(20)}, edi', f'mov dword ptr {st(24)}, esi']
    out += [f'pop {n("ax")}', f'mov dword ptr {st(16)}, eax'] + ['pop ' + r for r in reversed(save)] + ['ret']
    return '\n'.join(out)
d = sys.argv[1]
for wide in (False, True):
    with open(os.path.join(d, 'x64.s' if wide else 'x86.s'), 'w') as f:
        f.write('.intel_syntax noprefix\n.text\n')
        for k, (s, m) in enumerate(cases): f.write(f'.globl _t{k}\n.p2align 4\n' + body(k, s, wide) + '\n')
        if not wide: f.write('.globl _DllMain\n_DllMain: mov eax, 1\nret 12\n')
with open(os.path.join(d, 'cases.h'), 'w') as f:
    f.write('static const struct { const char *text; unsigned mask; } cases[] = {\n' + ''.join('{"%s", 0x%x},\n' % (s.replace('\n', '; '), m) for s, m in cases) + '};\n')
    f.write(''.join('void t%d(void);\n' % k for k in range(len(cases))) + '#define NCASES %d\n' % len(cases))
    f.write('#ifdef X64\nstatic void (*const fns[])(void) = {%s};\n#endif\n' % ', '.join('t%d' % k for k in range(len(cases))))
with open(os.path.join(d, 'x86.def'), 'w') as f: f.write('EXPORTS\n' + ''.join('t%d\n' % k for k in range(len(cases))))
