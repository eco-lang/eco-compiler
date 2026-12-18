#!/usr/bin/env python3
"""llgraph.py: unit-level reference graph with edge kinds, from `ecoc --emit=mlir-llvm` output and a unit log's
plan (functions.csv / plan.csv). Approximates eco-run's symgraph kinds: a direct `llvm.call @f` is Call; an
`llvm.mlir.addressof @f` whose value is an indirect call's callee in the same function is Call (eco-run: Call or
CallMismatch); any other reference is Address; a global's initialiser references are Address, entered transitively.

Library: load(llvm_mlir, plan_prefix) -> dict with
  names[fi], unit_of[fi], ops[u], members[u], refs[u] (plan.csv refs, sorted list),
  kinds[u] = {v: mask} (1 call, 4 address), caf[fi] (eco.caf_memo)
"""
import csv, re, pickle, os, sys

SYM = r'@("[^"]+"|[A-Za-z0-9_$.\-]+)'
TOP = re.compile(r'^  (llvm\.func|llvm\.mlir\.global)\b(.*?)' + SYM)
ADDR = re.compile(r'(%[A-Za-z0-9_]+) = llvm\.mlir\.addressof ' + SYM)
CALLD = re.compile(r'llvm\.call ' + SYM + r'\(')
CALLI = re.compile(r'llvm\.call (%[A-Za-z0-9_]+)\(')
ANY = re.compile(SYM)


def parse(path):
    """-> funcs {name: {'refs': {sym: mask}, 'caf': bool}}, globals {name: set(sym)}"""
    funcs, globs = {}, {}
    cur = None
    kind = None
    body = []
    def flush():
        if cur is None:
            return
        refs = {}
        addr = {}
        icallees = set()
        for line in body:
            for m in ADDR.finditer(line):
                addr[m.group(1)] = m.group(2).strip('"')
            for m in CALLI.finditer(line):
                icallees.add(m.group(1))
        for line in body:
            for m in CALLD.finditer(line):
                s = m.group(1).strip('"')
                refs[s] = refs.get(s, 0) | 1
            if 'llvm.mlir.addressof' in line:
                m = ADDR.search(line)
                if m:
                    s = m.group(2).strip('"')
                    refs[s] = refs.get(s, 0) | (1 if m.group(1) in icallees else 4)
                continue
            if 'llvm.call @' in line:
                continue
            for m in ANY.finditer(line):
                s = m.group(1).strip('"')
                refs[s] = refs.get(s, 0) | 4
        if kind == 'llvm.func':
            funcs[cur] = {'refs': refs, 'caf': cafflag}
        else:
            globs[cur] = set(refs)
    cafflag = False
    with open(path) as f:
        for line in f:
            m = TOP.match(line)
            if m:
                flush()
                kind = m.group(1)
                cur = m.group(3).strip('"')
                cafflag = 'eco.caf_memo' in line
                body = []
                # a one-line declaration (no body) still names the symbol
                continue
            if cur is not None:
                if line.startswith('  }') or line.startswith('  llvm.') or line.startswith('  func'):
                    if line.startswith('  }'):
                        flush()
                        cur = None
                        continue
                body.append(line)
    flush()
    return funcs, globs


def load(llvm_mlir, plan_prefix, cache=None):
    if cache and os.path.exists(cache):
        return pickle.load(open(cache, 'rb'))
    funcs, globs = parse(llvm_mlir)
    fr = list(csv.DictReader(open(plan_prefix + '.functions.csv')))
    names = [r['name'] for r in fr]
    unit_of = [int(r['unit']) for r in fr]
    byname = {n: i for i, n in enumerate(names)}
    pl = [l for l in open(plan_prefix + '.plan.csv') if not l.startswith('#')]
    rows = list(csv.DictReader(pl))
    U = len(rows)
    ops = [int(r['ops']) for r in rows]
    members = [[int(x) for x in r['members'].split()] if r['members'] else [] for r in rows]
    refs = [sorted(int(x) for x in r['refs'].split()) if r['refs'] else [] for r in rows]

    def unit_of_sym(s):
        i = byname.get('eco_main' if s == 'main' else s)
        return unit_of[i] if i is not None else None
    kinds = []
    missing = 0
    for u in range(U):
        k = {}
        seen = set()
        work = []
        def take(s, mask):
            v = unit_of_sym(s)
            if v is not None:
                if v != u:
                    k[v] = k.get(v, 0) | mask
            elif s in globs and s not in seen:
                seen.add(s)
                work.append(s)
        for fi in members[u]:
            n = names[fi]
            f = funcs.get('main' if n == 'eco_main' else n) or funcs.get(n)
            if f is None:
                missing += 1
                continue
            for s, mask in f['refs'].items():
                take(s, mask)
        while work:
            g = work.pop()
            for s in globs[g]:
                take(s, 4)
        kinds.append(k)
    caf = [bool((funcs.get(n) or {}).get('caf')) for n in names]
    d = dict(names=names, unit_of=unit_of, ops=ops, members=members, refs=refs, kinds=kinds, caf=caf,
             missing=missing)
    if cache:
        pickle.dump(d, open(cache, 'wb'))
    return d


if __name__ == '__main__':
    d = load(sys.argv[1], sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None)
    U = len(d['ops'])
    same = sum(1 for u in range(U) if sorted(d['kinds'][u]) == d['refs'][u])
    extra = sum(len(set(d['kinds'][u]) - set(d['refs'][u])) for u in range(U))
    lack = sum(len(set(d['refs'][u]) - set(d['kinds'][u])) for u in range(U))
    edges = sum(len(r) for r in d['refs'])
    from collections import Counter
    km = Counter(m for k in d['kinds'] for m in k.values())
    print(f'units {U} identical ref lists {same} edges {edges} extra {extra} missing {lack} '
          f'members without a body {d["missing"]} kind masks {dict(km)} cafs {sum(d["caf"])}')
