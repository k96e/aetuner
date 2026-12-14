#!/usr/bin/env python3
"""Locate a function from a PIC .so inside a static non-PIC executable by
normalised instruction-sequence matching, then report similarity.
Usage: sigmatch.py <lib.dis> <exe.dis> <func> [func...]"""
import re, sys, difflib
def parse(path):
    ins = []
    for ln in open(path):
        m = re.match(r'\s*([0-9a-f]+):\t(\S+)\t?(.*)$', ln.rstrip('\n'))
        if m: ins.append((int(m.group(1), 16), m.group(2), m.group(3)))
        elif re.match(r'^[0-9a-f]+ <', ln): ins.append((None, '<fn>', ln.strip()))
    return ins
def norm(op, args):
    args = re.sub(r'\s*@.*$', '', args)
    if op.startswith('b') and re.match(r'^[0-9a-f]+ <', args): return op + ' T'
    if op == 'bl' or op == 'blx': return 'bl'
    if '[pc' in args: return op + ' PCREL'
    if op == '.word': return '.word'
    if 'pc' in args.split(', ')[1:]: return op + ' PCADD'
    return op + ' ' + args
lib = parse(sys.argv[1]); exe = parse(sys.argv[2])
exe_n = [norm(o, a) for _, o, a in exe]
# index exe by 8-gram
K = 8; idx = {}
for i in range(len(exe_n) - K):
    idx.setdefault(tuple(exe_n[i:i+K]), []).append(i)
for fn in sys.argv[3:]:
    s = next(i for i, x in enumerate(lib) if x[1] == '<fn>' and ('<%s>:' % fn) in x[2])
    e = next(i for i in range(s + 1, len(lib)) if lib[i][1] == '<fn>')
    body = [x for x in lib[s+1:e] if x[1] != '.word']
    ln = [norm(o, a) for _, o, a in body]
    votes = {}
    for i in range(len(ln) - K):
        for j in idx.get(tuple(ln[i:i+K]), []): votes[j - i] = votes.get(j - i, 0) + 1
    if not votes: print(fn, 'NOT FOUND'); continue
    start, v = max(votes.items(), key=lambda kv: kv[1])
    cand = [x for x in exe[start:start + len(body) + 64] if x[1] not in ('.word', '<fn>')][:len(body)]
    cn = [norm(o, a) for _, o, a in cand]
    sm = difflib.SequenceMatcher(None, ln, cn, autojunk=False)
    same = sum(b.size for b in sm.get_matching_blocks())
    print('%-30s lib@%#x len=%d  -> robcat@%#x  identical-normalised=%d/%d (%.1f%%)  8gram-votes=%d' % (
        fn, body[0][0], len(body), exe[start][0], same, len(ln), 100.0 * same / len(ln), v))
