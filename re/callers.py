#!/usr/bin/env python3
"""For each call site of target addresses in a non-PIC ARM exe listing, find the
enclosing function (backward scan to a prologue after a return/literal pool),
and list strings it materialises via movw/movt plus notable calls.
Usage: callers.py <exe> <exe.dis> name=hexaddr ..."""
import re, sys, subprocess
exe, disf = sys.argv[1], sys.argv[2]
targets = dict((a.split('=')[1], a.split('=')[0]) for a in sys.argv[3:])
data = open(exe, 'rb').read()
ph = subprocess.run(['arm-linux-gnueabi-readelf', '-lW', exe], capture_output=True, text=True).stdout
loads = [tuple(int(x, 16) for x in m.groups()) for m in re.finditer(r'LOAD\s+0x([0-9a-f]+) 0x([0-9a-f]+) 0x[0-9a-f]+ 0x([0-9a-f]+)', ph)]
def cstr(v):
    for off, va, sz in loads:
        if va <= v < va + sz:
            o = v - va + off; e = data.find(b'\0', o)
            s = data[o:e]
            if 2 <= len(s) < 200 and all(32 <= c < 127 or c in (9, 10) for c in s): return s.decode()
L = [l.rstrip('\n') for l in open(disf)]
def addr(l):
    m = re.match(r'\s*([0-9a-f]+):', l); return m.group(1) if m else None
PRO = re.compile(r'\t(push\t\{[^}]*lr\}|strd\tr4, \[sp, #-\d+\]!|stmdb\tsp!, \{[^}]*lr\}|str\tlr, \[sp, #-4\]!)')
def fstart(i):
    j = i
    while j > 0:
        if PRO.search(L[j]):
            # make sure previous instr is a return / pool / branch => function boundary
            k = j - 1
            while k > 0 and not addr(L[k]): k -= 1
            p = L[k]
            if re.search(r'\t(pop\t\{[^}]*pc\}|bx\tlr|\.word|b\t[0-9a-f]+|ldmia?\tsp!?, \{[^}]*pc\}|ldr\tpc|udf|nop)', p) or 'ldmdb' in p:
                return j
        j -= 1
    return 0
def fend(s):
    j = s + 1
    while j < len(L) and not (PRO.search(L[j]) and fstart(j) == j): j += 1
    return j
seen = {}
for i, l in enumerate(L):
    m = re.search(r'\tbl\t([0-9a-f]+) ', l)
    if not m or m.group(1) not in targets: continue
    s = fstart(i); seen.setdefault(s, []).append((addr(l), targets[m.group(1)]))
for s, calls in sorted(seen.items()):
    e = fend(s)
    strs = []; regs = {}
    for l in L[s:e]:
        m = re.search(r'\tmovw\t(\w+), #(\d+)', l)
        if m: regs[m.group(1)] = int(m.group(2)); continue
        m = re.search(r'\tmovt\t(\w+), #(\d+)', l)
        if m and m.group(1) in regs:
            v = (int(m.group(2)) << 16) | regs.pop(m.group(1)); t = cstr(v)
            if t and t not in strs: strs.append(t)
    print('=== func @%s .. %s  (%d insns)' % (addr(L[s]), addr(L[e-1]), e - s))
    for a, n in calls: print('    call %-22s at %s' % (n, a))
    for t in strs[:40]: print('    str: %r' % t)
