#!/usr/bin/env python3
"""Find movw/movt pairs materialising a given address in an objdump listing.
Usage: xref2.py <file.dis> <hexaddr> [...]"""
import re, sys
L = open(sys.argv[1]).read().split('\n')
for a in sys.argv[2:]:
    v = int(a, 16); lo, hi = v & 0xffff, v >> 16
    for i, ln in enumerate(L):
        m = re.search(r'\tmovw\t(\w+), #%d\b' % lo, ln)
        if not m: continue
        r = m.group(1)
        for j in range(i + 1, min(i + 12, len(L))):
            if re.search(r'\tmovt\t%s, #%d\b' % (r, hi), L[j]):
                print(a, L[i].split(':')[0].strip()); break
