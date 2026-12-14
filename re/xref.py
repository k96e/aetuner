#!/usr/bin/env python3
"""Find code references to string literals in a non-PIC ARM executable.
Usage: xref.py <elf> <file.dis> <string> [...]  -> prints string vaddr and
literal-pool slots (.word) holding it, plus the ldr instructions using them."""
import re, sys, subprocess
elf, dis = sys.argv[1], sys.argv[2]
data = open(elf, 'rb').read()
ph = subprocess.run(['arm-linux-gnueabi-readelf', '-lW', elf], capture_output=True, text=True).stdout
loads = [tuple(int(x, 16) for x in m.groups()) for m in re.finditer(r'LOAD\s+0x([0-9a-f]+) 0x([0-9a-f]+) 0x[0-9a-f]+ 0x([0-9a-f]+)', ph)]
def o2v(o):
    for off, va, sz in loads:
        if off <= o < off + sz: return o - off + va
D = open(dis).read()
for s in sys.argv[3:]:
    b = s.encode() + b'\0'
    i = data.find(b)
    while i >= 0:
        if i == 0 or data[i-1] == 0:
            va = o2v(i)
            pools = re.findall(r'^\s*([0-9a-f]+):\t\.word\t0x%08x' % va, D, re.M)
            print('%-45s va=%#x pools=%s' % (s, va, pools))
            for p in pools:
                for m in re.finditer(r'^\s*([0-9a-f]+):\tldr\t(\w+), \[pc, #\d+\]\t@ %s' % p, D, re.M):
                    print('    ldr at', m.group(1))
        i = data.find(b, i + 1)
