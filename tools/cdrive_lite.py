#!/usr/bin/env python3
"""Make firmware/rm540_11.00/c_drive_lite.img: c_drive.img with the preinstalled Java suites (*.jar/*.jad in predefjava,
predefmenuapps and below) deleted from the directory tables. The JVM installs them on first boot and starves the UI task
for minutes of guest time (see docs/kernel.md Session 10); without them the phone just lacks those menu entries."""
import struct, sys
src = 'firmware/rm540_11.00/c_drive.img'; dst = 'firmware/rm540_11.00/c_drive_lite.img'
img = bytearray(open(src, 'rb').read())
bs = img[0:512]
bps = struct.unpack('<H', bs[11:13])[0]; spc = bs[13]; res = struct.unpack('<H', bs[14:16])[0]; nf = bs[16]
rootn = struct.unpack('<H', bs[17:19])[0]; spf = struct.unpack('<H', bs[22:24])[0]
fat = bytes(img[res * bps:(res + spf) * bps])
rootoff = (res + nf * spf) * bps; datoff = rootoff + rootn * 32
def nxt(c): return struct.unpack('<H', fat[c * 2:c * 2 + 2])[0]
def chain(c):
    out = []
    while 2 <= c < 0xFFF0: out.append(c); c = nxt(c)
    return out
def dir_regions(c):  # list of (offset, length) of directory clusters
    return [(datoff + (x - 2) * spc * bps, spc * bps) for x in chain(c)]
def process(regions, depth, in_java):
    removed = 0; lfn_idx = []
    raw = [(o + i, ) for o, l in regions for i in range(0, l, 32)]
    for (pos,) in raw:
        e = img[pos:pos + 32]
        if e[0] == 0: break
        if e[0] == 0xE5: lfn_idx = []; continue
        if e[11] == 0x0F: lfn_idx.append(pos); continue
        name = bytes(e[0:8]).decode('latin1').strip(); ext = bytes(e[8:11]).decode('latin1').strip().lower()
        if lfn_idx:
            ln = ''
            for lp in reversed(lfn_idx):
                le = img[lp:lp + 32]
                ln += (bytes(le[1:11]) + bytes(le[14:26]) + bytes(le[28:32])).decode('utf-16le').split('\x00')[0].split('\uffff')[0]
            name = ln
            if '.' in ln: ext = ln.rsplit('.', 1)[1].lower()
        attr = e[11]; cl = struct.unpack('<H', e[26:28])[0]
        if attr & 0x10:
            if name not in ('.', '..') and depth > 0:
                nj = in_java or name.lower().startswith(('predefjava', 'predefmenuapps'))
                removed += process(dir_regions(cl), depth - 1, nj)
        elif in_java and ext in ('jar', 'jad'):
            for p in lfn_idx + [pos]: img[p] = 0xE5
            removed += 1
        lfn_idx = []
    return removed
def find_dirs():
    return process([(rootoff, rootn * 32)], 4, False)
print('deleted', find_dirs(), 'entries')
open(dst, 'wb').write(img)
