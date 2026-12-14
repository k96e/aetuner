#!/usr/bin/env python3
"""Resolve PC-relative string literals ('ldr rX,[pc,#n]' + 'add rX, pc, rX') in a
function of an ARM shared object.  Usage: strrefs.py <lib.so> <file.dis> <func>"""
import re, sys, subprocess
so, dis, fn = sys.argv[1:4]
data = open(so, 'rb').read()
# map vaddr->file offset using program headers (PT_LOAD)
ph = subprocess.run(['arm-linux-gnueabi-readelf', '-lW', so], capture_output=True, text=True).stdout
loads = [tuple(int(x, 16) for x in m.groups()) for m in re.finditer(r'LOAD\s+0x([0-9a-f]+) 0x([0-9a-f]+) 0x[0-9a-f]+ 0x([0-9a-f]+)', ph)]
def v2o(v):
    for off, va, sz in loads:
        if va <= v < va + sz: return v - va + off
words = {}; lines = []; on = False
for ln in open(dis):
    if re.match(r'^[0-9a-f]+ <%s>:' % re.escape(fn), ln): on = True; continue
    if on and not ln.strip(): break
    if on: lines.append(ln)
for ln in lines:
    m = re.match(r'\s*([0-9a-f]+):\t\.word\t0x([0-9a-f]+)', ln)
    if m: words[int(m.group(1), 16)] = int(m.group(2), 16)
pend = {}
for ln in lines:
    m = re.match(r'\s*([0-9a-f]+):\tldr\t(\w+), \[pc, #\d+\]\t@ ([0-9a-f]+)', ln)
    if m and int(m.group(3), 16) in words: pend[m.group(2)] = words[int(m.group(3), 16)]; continue
    m = re.match(r'\s*([0-9a-f]+):\tadd\t(\w+), pc, (\w+)', ln)
    if m and m.group(3) in pend:
        tgt = int(m.group(1), 16) + 8 + pend.pop(m.group(3))
        o = v2o(tgt)
        if o is not None:
            s = data[o:data.index(b'\0', o)]
            if 3 <= len(s) < 300 and all(32 <= c < 127 or c in (9, 10) for c in s):
                print('%s: %r' % (m.group(1), s.decode()))
