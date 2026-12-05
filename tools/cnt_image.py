#!/usr/bin/env python3
"""Build the C: drive FAT16 image from a BB5 content image (rm540__*.image_b_*).

    tools/cnt_image.py IN.image_b OUT.img

Blocks (type 0x54 sub 0x30, 21-byte sub: 00 03 00 csum16 u32 8, u32 ffffffff, u32 len, u32 byte address) hold slices of one
FAT16 volume (the boot sector says total sectors); unwritten parts are zero. Used by the kernel HLE of the media read/write
(src/boot/hle_patches.cpp, drive 3)."""
import struct
import sys

d = open(sys.argv[1], 'rb').read()
hlen = struct.unpack('>I', d[1:5])[0]
o = 5 + hlen
parts = []
while o < len(d):
    assert d[o + 1] == 1 and d[o + 2] == 0x30, hex(o)
    sl = d[o + 3]
    sub = d[o + 4:o + 4 + sl]
    ln, addr = struct.unpack('>II', sub[13:21])
    o2 = o + 5 + sl
    parts.append((addr, d[o2:o2 + ln]))
    o = o2 + ln
tot = struct.unpack('<I', parts[0][1][32:36])[0] * struct.unpack('<H', parts[0][1][11:13])[0]
img = bytearray(max(tot, max(a + len(p) for a, p in parts)))
for a, p in parts:
    img[a:a + len(p)] = p
open(sys.argv[2], 'wb').write(img)
print(f'{len(parts)} blocks, volume {len(img):#x} bytes')
