#!/usr/bin/env python3
"""Transitive call graph of functions in an objdump -d listing (same object only).
Usage: callgraph.py <file.dis> <func> [func...]"""
import re, sys
dis = open(sys.argv[1]).read().split('\n')
funcs = {}; cur = None
for ln in dis:
    m = re.match(r'^([0-9a-f]+) <([^>]+)>:$', ln)
    if m: cur = m.group(2); funcs[cur] = []; continue
    if cur is None: continue
    m = re.search(r'\t(bl|blx|b|bne|beq|bgt|blt|bge|ble|bhi|bls|bcc|bcs)\s+[0-9a-f]+ <([^>+]+)(\+0x[0-9a-f]+)?>', ln)
    if m and (m.group(1) in ('bl','blx') or m.group(3) is None) and m.group(2) != cur:
        funcs[cur].append(m.group(2))
for root in sys.argv[2:]:
    seen, stack, ext = set(), [root], set()
    while stack:
        f = stack.pop()
        if f in seen: continue
        seen.add(f)
        for t in funcs.get(f, []):
            if t.endswith('@plt'): ext.add(t[:-4])
            else: stack.append(t)
    print(f"{root}:\n  internal: {sorted(seen - {root})}\n  external: {sorted(ext)}")
