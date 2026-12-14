#!/usr/bin/env python3
"""Print an address range of a listing, annotating movw/movt string literals."""
import re, sys, subprocess
exe, disf, a0, a1 = sys.argv[1], sys.argv[2], int(sys.argv[3], 16), int(sys.argv[4], 16)
data = open(exe, 'rb').read()
ph = subprocess.run(['arm-linux-gnueabi-readelf', '-lW', exe], capture_output=True, text=True).stdout
loads = [tuple(int(x, 16) for x in m.groups()) for m in re.finditer(r'LOAD\s+0x([0-9a-f]+) 0x([0-9a-f]+) 0x[0-9a-f]+ 0x([0-9a-f]+)', ph)]
def cstr(v):
    for off, va, sz in loads:
        if va <= v < va + sz:
            o = v - va + off; e = data.find(b'\0', o); s = data[o:e]
            if 2 <= len(s) < 120 and all(32 <= c < 127 or c in (9, 10) for c in s): return s.decode()
regs = {}
for l in open(disf):
    m = re.match(r'\s*([0-9a-f]+):\t(.*)$', l.rstrip('\n'))
    if not m: continue
    a = int(m.group(1), 16)
    if a < a0: continue
    if a > a1: break
    t = m.group(2); extra = ''
    mm = re.search(r'movw\t(\w+), #(\d+)', t)
    if mm: regs[mm.group(1)] = int(mm.group(2))
    mm = re.search(r'movt\t(\w+), #(\d+)', t)
    if mm and mm.group(1) in regs:
        v = (int(mm.group(2)) << 16) | regs.pop(mm.group(1)); s = cstr(v)
        extra = '   ; %#x %r' % (v, s) if s else '   ; %#x' % v
    print('%x:\t%s%s' % (a, t, extra))
