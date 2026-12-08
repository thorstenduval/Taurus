#!/usr/bin/env python3
"""Parse a Nokia BB5 flash file (.mcusw, .ppm, .image) into its header and data blocks.

    tools/mcusw.py info FILE            header records and a block summary
    tools/mcusw.py blocks FILE          one line per block
    tools/mcusw.py merge PPMFILE FLASH.BIN   overlay a language pack (PPM) onto flash.bin
    tools/mcusw.py extract FILE OUTDIR [VARIANT]  flash.bin + one file per partition (VARIANT 0 or 1)

Layout (worked out from rm540__11.00.mcusw, see docs/firmware.md):
  0xB2, u32 header length, u32 record count, records (tag, len, value)
  then blocks:  type, count(=1), subtype, sublen, sub[sublen], header checksum byte, data[len]
  sub holds a u16 checksum, u32 length and u32 address (offsets differ for named blocks).
"""
import os
import struct
import sys
from collections import Counter, defaultdict


def parse_header(d):
    if d[0] != 0xB2:
        raise ValueError("not a BB5 flash file (first byte is not 0xB2)")
    hlen, count = struct.unpack(">II", d[1:9])
    recs, o = [], 9
    end = 5 + hlen
    while o < end and len(recs) < count:
        tag = d[o]
        if tag == 0xEE:                      # long record: 16-bit length
            ln = struct.unpack(">H", d[o + 1:o + 3])[0]
            recs.append((tag, d[o + 3:o + 3 + ln]))
            o += 3 + ln
        else:
            ln = d[o + 1]
            recs.append((tag, d[o + 2:o + 2 + ln]))
            o += 2 + ln
    return recs, end


class Block:
    __slots__ = ("off", "type", "subtype", "sub", "length", "addr", "csum", "name", "data_off")

    def __repr__(self):
        return (f"{self.off:#010x} type {self.type:#04x} sub {self.subtype:#04x}/{len(self.sub)} "
                f"addr {self.addr:#010x} len {self.length:#08x} {self.name}")


def parse_blocks(d, start):
    o, out = start, []
    while o < len(d):
        b = Block()
        b.off, b.type = o, d[o]
        if d[o + 1] != 0x01:
            raise ValueError(f"unexpected block count byte {d[o + 1]:#x} at {o:#x}: {d[o:o + 24].hex()}")
        b.subtype, sublen = d[o + 2], d[o + 3]
        b.sub = d[o + 4:o + 4 + sublen]
        b.csum = d[o + 4 + sublen]
        b.name = ""
        if sublen >= 45:
            # named block: 4 bytes, 16-byte hash, 12-byte name, 00 03 00, u16 csum, u32 len, u32 addr, [extra]
            b.name = b.sub[20:32].split(b"\0")[0].decode("ascii", "replace")
            b.length, b.addr = struct.unpack(">II", b.sub[37:45])
        else:
            # plain block: 00 03 00, u16 csum, 1 byte, u32 len, u32 addr
            b.length, b.addr = struct.unpack(">II", b.sub[6:14])
        b.data_off = o + 5 + sublen
        out.append(b)
        o = b.data_off + b.length
    return out


def variant_of(b):
    """Named blocks come in two variants (first 4 bytes of sub, e.g. 7b045400 / 38f31275)."""
    return b.sub[:4].hex() if b.name else None


def extract(d, blocks, outdir, variant):
    """Write flash.bin (whole NAND content, 0xFF where empty) and one file per partition.

    A partition is a named 0x400-ish header block plus the plain data blocks after it, up to the next
    named block. variant picks which copy of the named blocks to use (0 = first seen, 1 = second).
    """
    os.makedirs(outdir, exist_ok=True)
    variants = []
    for b in blocks:
        v = variant_of(b)
        if v and v not in variants:
            variants.append(v)
    keep = variants[variant] if variants else None
    use = [b for b in blocks if not b.name or variant_of(b) == keep]
    size = max(b.addr + b.length for b in use)
    flash = bytearray(b"\xff" * size)
    for b in use:
        flash[b.addr:b.addr + b.length] = d[b.data_off:b.data_off + b.length]
    open(os.path.join(outdir, "flash.bin"), "wb").write(flash)
    print(f"variants {variants}, using {keep}")
    print(f"flash.bin {size:#x} bytes")
    named = sorted((b for b in use if b.name), key=lambda b: b.addr)
    starts = [b.addr for b in named] + [size]
    lines = []
    for i, b in enumerate(named):
        hdr = d[b.data_off:b.data_off + b.length]
        # data that follows the header, until the next named block
        end = b.addr + b.length
        for x in sorted((x for x in use if not x.name and b.addr + b.length <= x.addr < starts[i + 1]),
                        key=lambda x: x.addr):
            end = max(end, x.addr + x.length)
        body = flash[b.addr + b.length:end]
        fn = f"{b.addr:08x}_{b.name.replace('+', '_')}"
        open(os.path.join(outdir, fn + ".hdr"), "wb").write(hdr)
        if body:
            open(os.path.join(outdir, fn + ".bin"), "wb").write(body)
        lines.append(f"{b.addr:#010x} {b.name:12s} header {len(hdr):#07x}  body {len(body):#09x}"
                     f"  ({b.addr + b.length:#010x}..{end:#010x})")
    open(os.path.join(outdir, "partitions.txt"), "w").write("\n".join(lines) + "\n")
    print("\n".join(lines))


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    cmd, path = sys.argv[1], sys.argv[2]
    d = open(path, "rb").read()
    recs, start = parse_header(d)
    blocks = parse_blocks(d, start)
    if cmd == "info":
        for tag, v in recs:
            txt = "".join(chr(c) if 32 <= c < 127 else "." for c in v[:40])
            print(f"rec {tag:#04x} len {len(v):3d} {v[:24].hex()} {txt}")
        print(f"{len(blocks)} blocks, data {sum(b.length for b in blocks):#x} bytes")
        kinds = Counter((b.type, b.subtype, b.name) for b in blocks)
        for (t, s, n), c in sorted(kinds.items()):
            sel = [b for b in blocks if (b.type, b.subtype, b.name) == (t, s, n)]
            lo = min(b.addr for b in sel)
            hi = max(b.addr + b.length for b in sel)
            print(f"  type {t:#04x} sub {s:#04x} {n or '-':12s} x{c:5d}  addr {lo:#010x}..{hi:#010x}"
                  f"  bytes {sum(b.length for b in sel):#x}")
    elif cmd == "blocks":
        for b in blocks:
            print(b)
    elif cmd == "merge":
        # merge FILE FLASH.BIN: overlay the data blocks of a language pack (PPM) onto an extracted flash.bin
        fl = bytearray(open(sys.argv[3], "rb").read())
        end = max(b.addr + b.length for b in blocks)
        if end > len(fl):
            fl += b"\xff" * (end - len(fl))
        for b in blocks:
            fl[b.addr:b.addr + b.length] = d[b.data_off:b.data_off + b.length]
        open(sys.argv[3], "wb").write(fl)
        print(f"merged {len(blocks)} blocks ({min(b.addr for b in blocks):#x}..{end:#x}) into {sys.argv[3]}")
    elif cmd == "extract":
        extract(d, blocks, sys.argv[3], int(sys.argv[4]) if len(sys.argv) > 4 else 0)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
