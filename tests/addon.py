# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes a graphics add-on of our own for Launcher/test.sh: a 32-bit d3d9.dll that hands everything to the system's. addon.py <file> [64|junk]"""
import struct
import sys

BASE, at = 0x10000000, 0x1000
kind = sys.argv[2] if len(sys.argv) > 2 else ''
code, labels, uses = bytearray(), {}, []


def label(n): labels[n] = len(code)
def ref(n): uses.append((len(code), n)); code.extend(bytes(4))
def rva(n): return at + labels[n]


label('main'); code += b'\xb8\x01\0\0\0\xc2\x0c\0'                                          # mov eax, 1; ret 12
label('create')                                                                              # IDirect3D9 *Direct3DCreate9(version)
code += b'\x68'; ref('path'); code += b'\xff\x15'; ref('iat0')                               # LoadLibraryA(path)
code += b'\x50\x68'; ref('check'); code += b'\xff\x74\x24\x04\xff\x15'; ref('iat1')             # GetProcAddress(it, check), kept to call it:
code += b'\xff\xd0\x58'                                                                     # a real add-on passes D3DX's call on without looking
code += b'\x68'; ref('name'); code += b'\x50\xff\x15'; ref('iat1')                           # GetProcAddress(it, name)
code += b'\xff\x74\x24\x04\xff\xd0\xc2\x04\0'                                                # push [esp+4]; call eax; ret 4
for n, t in (('path', b'C:\\WINDOWS\\system32\\d3d9.dll'), ('name', b'Direct3DCreate9'), ('check', b'Direct3DShaderValidatorCreate9'), ('self', b'd3d9.dll'), ('kernel', b'KERNEL32.dll'), ('f0', b'\0\0LoadLibraryA'), ('f1', b'\0\0GetProcAddress')):
    code += bytes(-len(code) % 4); label(n); code += t + b'\0'
code += bytes(-len(code) % 4)
label('ilt'); code += struct.pack('<3I', rva('f0'), rva('f1'), 0)
label('iat0'); labels['iat1'] = labels['iat0'] + 4; code += struct.pack('<3I', rva('f0'), rva('f1'), 0)
label('imports'); code += struct.pack('<5I', rva('ilt'), 0, 0, rva('kernel'), rva('iat0')) + bytes(20)
label('funcs'); code += struct.pack('<I', rva('create'))
label('names'); code += struct.pack('<I', rva('name'))
label('ords'); code += struct.pack('<2H', 0, 0)
label('exports'); code += struct.pack('<2I2H7I', 0, 0, 0, 0, rva('self'), 1, 1, 1, rva('funcs'), rva('names'), rva('ords'))
for where, n in uses: struct.pack_into('<I', code, where, BASE + rva(n))
fix = [0x3000 | where for where, _ in uses]; fix += [0] * (len(fix) % 2)
reloc = struct.pack('<2I', at, 8 + 2 * len(fix)) + struct.pack('<%dH' % len(fix), *fix)
pad = lambda b: bytes(b) + bytes(-len(b) % 0x200)
dirs = [(0, 0)] * 16; dirs[0] = rva('exports'), 40; dirs[1] = rva('imports'), 40; dirs[5] = 0x2000, len(reloc)
optional = struct.pack('<HBB9I6H4I2H6I', 0x10b, 14, 0, 0x200, 0x200, 0, rva('main'), at, 0x2000, BASE, 0x1000, 0x200, 5, 1, 0, 0, 5, 1, 0, 0x3000, 0x200, 0, 2, 0, 0x100000, 0x1000, 0x100000, 0x1000, 0, 16) + b''.join(struct.pack('<2I', *d) for d in dirs)
head = b'MZ' + bytes(58) + struct.pack('<I', 64) + b'PE\0\0' + struct.pack('<2H3I2H', 0x8664 if kind == '64' else 0x14c, 2, 0, 0, 0, len(optional), 0x2102) + optional
head += struct.pack('<8s6I2HI', b'.text', len(code), at, len(pad(code)), 0x200, 0, 0, 0, 0, 0xe0000020) + struct.pack('<8s6I2HI', b'.reloc', len(reloc), 0x2000, 0x200, 0x200 + len(pad(code)), 0, 0, 0, 0, 0x42000040)
with open(sys.argv[1], 'wb') as f: f.write(pad(head)[:0x90 if kind == 'junk' else None] + pad(code) * (kind != 'junk') + pad(reloc) * (kind != 'junk'))
