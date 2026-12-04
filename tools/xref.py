#!/usr/bin/env python3
"""List strings of a loader body, or code locations referring to an offset: xref.py ada|ldr [hexoff-or-substring]"""
import re, sys
P = {'ada': ('000a0e00_ADA.bin', 0x08001000), 'ldr': ('000a4000_RAP3NAND.bin', 0x10010400)}
f, base = P[sys.argv[1]]
d = open('firmware/rm540_11.00/v0/' + f, 'rb').read()
arg = sys.argv[2] if len(sys.argv) > 2 else None
strs = [(m.start(), m.group().decode()) for m in re.finditer(rb'[ -~]{5,}', d)]
if arg is None:
    for o, s in strs: print('%05x %s' % (o, s[:100]))
    sys.exit()
targets = []
try:
    targets = [int(arg, 16)]
except ValueError:
    targets = [o for o, s in strs if arg.lower() in s.lower()]
for t in targets:
    print('target %05x' % t)
    for a in range(0, len(d) - 2, 2):
        op = int.from_bytes(d[a:a+2], 'little')
        if (op & 0xF800) == 0x4800:   # ldr rN,[pc,#imm]
            lit = ((a + 4) & ~3) + (op & 0xFF) * 4
            if lit + 4 <= len(d) and int.from_bytes(d[lit:lit+4], 'little') - base == t: print('  ldr at %05x' % a)
        if (op & 0xF800) == 0xA000:   # adr
            if ((a + 4) & ~3) + (op & 0xFF) * 4 == t: print('  adr at %05x' % a)
    for a in range(0, len(d) - 4, 4):
        if int.from_bytes(d[a:a+4], 'little') - base == t: print('  word at %05x' % a)
