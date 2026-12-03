#!/usr/bin/env python3
"""List the constants a Thumb image loads with `ldr rX, [pc, #imm]`, grouped by address region.

    tools/literals.py IMAGE [START_OFFSET]

Linear-sweep disassembly (Capstone, Thumb), so data mixed into code adds some noise; constants that
are loaded from several places are the trustworthy ones.
"""
import struct
import sys
from collections import Counter

from capstone import CS_ARCH_ARM, CS_MODE_THUMB, Cs


def literals(d, start=0):
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    md.skipdata = True
    found = Counter()
    for ins in md.disasm(d[start:], start):
        if ins.mnemonic.startswith("ldr") and "[pc" in ins.op_str:
            try:
                imm = int(ins.op_str.split("#")[-1].rstrip("]"), 0)
            except ValueError:
                continue
            addr = ((ins.address + 4) & ~3) + imm
            if addr + 4 <= len(d):
                found[struct.unpack_from("<I", d, addr)[0]] += 1
    return found


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    d = open(sys.argv[1], "rb").read()
    start = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0
    found = literals(d, start)
    regions = Counter()
    for v, c in found.items():
        regions[v >> 24] += c
    print("by top byte:", " ".join(f"{k:02x}xxxxxx:{v}" for k, v in sorted(regions.items())))
    for v, c in sorted(found.items()):
        if v >= 0x01000000:
            print(f"  {v:#010x}  x{c}")


if __name__ == "__main__":
    main()
