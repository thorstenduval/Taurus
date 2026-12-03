#!/usr/bin/env python3
"""Tiny helper to assemble ARM/Thumb snippets with clang (used to write unit-test words).

  tools/asm.py arm 'add r0, r1, r2' 'ldrd r2, r3, [r4]'
  tools/asm.py thumb 'adds r0, r1, r2' 'bl .+16'
  tools/asm.py fill file.in   # replaces @a(...)/@t(...) markers with `0xWORD /*asm*/` text on stdout
"""
import re
import struct
import subprocess
import sys
import tempfile
import os


def assemble(mode, text):
    hdr = '.syntax unified\n.arch armv5te\n' + ('.thumb\n' if mode == 'thumb' else '.arm\n')
    with tempfile.TemporaryDirectory() as d:
        src, obj = os.path.join(d, 'a.s'), os.path.join(d, 'a.o')
        open(src, 'w').write(hdr + text + '\n')
        r = subprocess.run(['clang', '-target', 'armv5te-none-eabi', '-c', src, '-o', obj], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit('assembler error for %r:\n%s' % (text, r.stderr))
        data = open(obj, 'rb').read()
    shoff, = struct.unpack_from('<I', data, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', data, 0x2E)
    secs = [struct.unpack_from('<IIIIIIIIII', data, shoff + i * shentsize) for i in range(shnum)]
    stroff = secs[shstrndx][4]
    for s in secs:
        name = data[stroff + s[0]:data.index(b'\0', stroff + s[0])]
        if name == b'.text':
            return data[s[4]:s[4] + s[5]]
    raise SystemExit('no .text')


_pad_len = {}


_cache_path = os.path.join(tempfile.gettempdir(), 'taurus_asm_cache.json')
try:
    import json
    _cache = json.load(open(_cache_path))
except Exception:
    _cache = {}


def words(mode, text):
    key = mode + ':' + text
    if key not in _cache:
        _cache[key] = _words(mode, text)
        json.dump(_cache, open(_cache_path, 'w'))
    return _cache[key]


def _words(mode, text):
    pad = '\n.rept 16\nnop\n.endr'
    if mode not in _pad_len:
        _pad_len[mode] = len(assemble(mode, pad))
    b = assemble(mode, text + pad)[:-_pad_len[mode]]
    if mode == 'arm':
        return ['0x%08X' % w for w in struct.unpack('<%dI' % (len(b) // 4), b)]
    return ['0x%04X' % h for h in struct.unpack('<%dH' % (len(b) // 2), b)]


def fill(path):
    """Expand markers in a template: @a(asm) ARM word, @t(asm) Thumb halfword(s), @v(python-expr) 32-bit value."""
    src = open(path).read()
    out, i = [], 0
    while i < len(src):
        m = re.compile(r'@([atv])\(').search(src, i)
        if not m:
            out.append(src[i:])
            break
        out.append(src[i:m.start()])
        j, depth = m.end(), 1
        while depth:
            depth += {'(': 1, ')': -1}.get(src[j], 0)
            j += 1
        text = src[m.end():j - 1]
        if m.group(1) == 'v':
            out.append('0x%08XU' % (eval(text, {}) & 0xFFFFFFFF))
        else:
            mode = 'arm' if m.group(1) == 'a' else 'thumb'
            out.append(', '.join(words(mode, text)) + ' /* ' + text + ' */')
        i = j
    sys.stdout.write(''.join(out))


if __name__ == '__main__':
    if sys.argv[1] == 'fill':
        fill(sys.argv[2])
    else:
        for t in sys.argv[2:]:
            print(', '.join(words(sys.argv[1], t)), '//', t)
