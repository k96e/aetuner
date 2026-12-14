#!/usr/bin/env python3
"""Extract VirtReg-offset <-> struct-offset mappings from an objdump listing of a
HiSilicon AE MPI Get/Set function, by light-weight symbolic register tracking.
Symbols: V = AE ext-vreg block base (value produced by 'lsl rN, rN, #12'),
         S = user struct pointer (r1 on entry, copied to another reg).
Usage: fieldmap.py <file.dis> <func>"""
import re, sys
lines = []; on = False
for ln in open(sys.argv[1]):
    if re.match(r'^[0-9a-f]+ <%s>:' % re.escape(sys.argv[2]), ln): on = True; continue
    if on and ln.strip() == '': break
    if on: lines.append(ln.rstrip('\n'))
R = {'r1': ('S', 0)}
def imm(s):
    s = s.strip().lstrip('#'); return int(s, 0)
out = []
def val(r): return R.get(r)
for ln in lines:
    m = re.match(r'\s*([0-9a-f]+):\t(\w+)\t(.*?)(\s+@.*)?$', ln)
    if not m: continue
    addr, op, args = m.group(1), m.group(2), m.group(3)
    a = [x.strip() for x in re.split(r',(?![^\[]*\])', args)]
    base_op = re.sub(r'(eq|ne|hi|ls|cc|cs|ge|lt|gt|le|mi|pl)$', '', op) if op not in ('bl','bls','bhi') else op
    try:
        if base_op in ('mov',) and len(a) == 2:
            if a[1].startswith('#'): R[a[0]] = ('C', imm(a[1]))
            else: R[a[0]] = val(a[1])
        elif base_op == 'lsl' and len(a) == 3 and a[2] == '#12':
            R[a[0]] = ('V', 0)
        elif base_op in ('add', 'sub') and len(a) == 3 and a[2].startswith('#'):
            v = val(a[1]); k = imm(a[2]) * (1 if base_op == 'add' else -1)
            R[a[0]] = (v[0], v[1] + k) if v and v[0] in ('V', 'S', 'C') else None
        elif base_op in ('and', 'ubfx', 'ands', 'lsr', 'uxth', 'uxtb', 'tst') and a and a[0] in R or base_op in ('and','ubfx','ands','lsr','uxth','uxtb'):
            src = val(a[1]) if len(a) > 1 else None
            if base_op == 'tst': pass
            elif src and src[0] in ('RD', 'F'): R[a[0]] = src + (('%s %s' % (op, ','.join(a[2:]))),) if len(src) < 5 else src
            else: R[a[0]] = None
        elif op == 'bl':
            t = re.search(r'<(\w+)@plt>', args)
            fn = t.group(1) if t else args
            r0 = val('r0'); r1 = val('r1')
            if fn.startswith('IO_READ'):
                w = int(fn[7:]) // 8
                R['r0'] = ('RD', r0[1] if r0 and r0[0] == 'V' else r0, w, addr)
            elif fn.startswith('IO_WRITE'):
                w = int(fn[8:]) // 8
                out.append(('W', r0[1] if r0 and r0[0] == 'V' else r0, w, r1, addr))
                R['r0'] = None
            else:
                R['r0'] = None
            for r in ('r1', 'r2', 'r3', 'ip'): R[r] = None
        elif base_op in ('str', 'strh', 'strb') and len(a) >= 2:
            mm = re.match(r'\[(\w+)(?:, #(-?\w+))?\](!?)', a[1])
            if mm:
                b = val(mm.group(1)); off = int(mm.group(2), 0) if mm.group(2) else 0
                src = val(a[0])
                if b and b[0] == 'S' and src and src[0] == 'RD':
                    w = {'str': 4, 'strh': 2, 'strb': 1}[base_op]
                    out.append(('R', src[1], src[2], b[1] + off, w, addr, src[4:] if len(src) > 4 else ()))
        elif base_op in ('ldr', 'ldrh', 'ldrb', 'ldrsh', 'ldrsb') and len(a) >= 2:
            mm = re.match(r'\[(\w+)(?:, #(-?\w+))?\]$', a[1])
            b = val(mm.group(1)) if mm else None
            if b and b[0] == 'S':
                off = int(mm.group(2), 0) if mm.group(2) else 0
                R[a[0]] = ('F', b[1] + off, {'ldr': 4}.get(base_op, 2 if 'h' in base_op else 1), addr)
            else:
                R[a[0]] = None
        elif base_op in ('ldrd', 'strd', 'vldr', 'vstr', 'cmp', 'cmn', 'b', 'bne', 'beq', 'push', 'pop', 'bx', 'bhi', 'bls'):
            pass
        elif a:
            R[a[0]] = None
    except Exception as e:
        pass
for o in out:
    if o[0] == 'R':
        _, voff, vw, soff, sw, ad, ops = o
        vs = ('V+0x%03x' % voff) if isinstance(voff, int) else str(voff)
        print('GET  %-9s u%-2d -> struct+%-4d (%d)  @%s %s' % (vs, vw*8, soff, sw, ad, ' '.join(ops)))
    else:
        _, voff, vw, src, ad = o
        vs = ('V+0x%03x' % voff) if isinstance(voff, int) else str(voff)
        ss = ('struct+%d(%d)' % (src[1], src[2])) if src and src[0] == 'F' else str(src)
        print('SET  %-9s u%-2d <- %-18s @%s' % (vs, vw*8, ss, ad))
