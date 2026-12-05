#!/usr/bin/env python3
"""Disassemble a firmware partition body: dis.py ada|ldr|k <body offset hex (k: virtual address - 0xF0100400)> [count] [arm]"""
import sys
from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB, CS_MODE_ARM
P = {'ada': ('000a0e00_ADA.bin', 0x08001000, 0), 'ldr': ('000a4000_RAP3NAND.bin', 0x10010400, 0),
     'k': ('005e0000_MCUSW.bin', 0xF0100400, 0), 'f3': ('010e0000_MCUSW1.bin', 0xF3000400, 0)}
name, off = sys.argv[1], int(sys.argv[2], 16)
cnt = int(sys.argv[3]) if len(sys.argv) > 3 else 40
arm = len(sys.argv) > 4
f, base, hdr = P[name]
d = open('firmware/rm540_11.00/v0/' + f, 'rb').read()[hdr:]
md = Cs(CS_ARCH_ARM, CS_MODE_ARM if arm else CS_MODE_THUMB)
md.skipdata = True
for i in md.disasm(d[off:off + cnt * 4], base + off):
    note = ''
    if i.mnemonic == 'ldr' and '[pc, #' in i.op_str and not arm:
        imm = int(i.op_str.split('#')[1].rstrip(']'), 0)
        a = ((i.address + 4) & ~3) + imm - base
        if 0 <= a + 4 <= len(d):
            note = '   ; =0x%08x' % int.from_bytes(d[a:a + 4], 'little')
    print('%08x (body %05x): %-8s %s%s' % (i.address, i.address - base, i.mnemonic, i.op_str, note))
    cnt -= 1
    if cnt <= 0:
        break
