#!/usr/bin/env python3
"""Guess the load address of a raw ARM image by string-pointer voting.

    tools/findbase.py IMAGE [ALIGN]

For each aligned candidate base B, count the 32-bit little-endian words W with W - B landing exactly
on the start of a printable, NUL-terminated string in the image. The right base gets far more hits.
"""
import re
import struct
import sys
from collections import Counter, defaultdict


def string_starts(d, minlen=6):
    return [m.start() for m in re.finditer(rb"(?<=\x00)[\x20-\x7e\t\n\r]{%d,}\x00" % minlen, d)]


def vote(d, align=0x1000, top=8):
    starts = string_starts(d)
    buckets = defaultdict(list)
    for s in starts:
        buckets[s % align].append(s)
    n = len(d) // 4
    words = set(struct.unpack_from(f"<{n}I", d))      # unique words: each counts once
    votes = Counter()
    for w in words:
        for s in buckets.get(w % align, ()):
            b = w - s
            if b >= 0:
                votes[b] += 1
    return len(starts), votes.most_common(top)


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    d = open(sys.argv[1], "rb").read()
    align = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0x1000
    nstr, best = vote(d, align)
    print(f"{sys.argv[1]}: {len(d):#x} bytes, {nstr} strings")
    for b, c in best:
        print(f"  base {b:#010x}  {c} string pointers")


if __name__ == "__main__":
    main()
