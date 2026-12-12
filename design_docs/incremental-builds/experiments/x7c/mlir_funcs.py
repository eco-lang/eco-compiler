#!/usr/bin/env python3
"""Per-function comparison of two text MLIR modules (mlir-opt generic/pretty text),
robust to the fresh-name counters that differ run to run.

Usage: mlir_funcs.py A.txt B.txt [--modules mods.txt] [--json out.json] [--examples N] [--dump-dir D]

Every top-level op is one item, named by its symbol (func.func @sym / sym_name = "...").
base(sym) = sym with every digit run replaced by '#'.
Level 1 ("own text"): an item's text with every @symbol reference replaced by @base(symbol).
   Items are grouped by base(sym); within a group the two sides' level-1 texts are compared
   as multisets.  Unmatched items on A are "removed/changed", on B "added/changed".
Level 2 ("own text + callee identity"): references are @base{h1(callee)}, i.e. a caller also
   counts as changed when a callee's own text changed (one level, not transitive).
"""
import sys, re, json, hashlib, collections, argparse, os

SYMREF = re.compile(r'@([A-Za-z0-9_$.]+)')
FUNC_HDR = re.compile(r'^  func\.func (?:private |public )?@([A-Za-z0-9_$.]+)\(')
SYMNAME = re.compile(r'sym_name = "([^"]+)"')
DIG = re.compile(r'\d+')


def base(sym):
    return DIG.sub('#', sym)


def h(s):
    return hashlib.sha1(s.encode()).hexdigest()[:16]


def parse(path):
    items = {}  # sym -> text
    order = []
    cur = None
    cur_sym = None
    with open(path) as f:
        for line in f:
            if cur is not None:
                cur.append(line)
                if line == '  }\n':
                    items[cur_sym] = ''.join(cur)
                    order.append(cur_sym)
                    cur = None
                continue
            if line.startswith('  ') and not line.startswith('   '):
                m = FUNC_HDR.match(line)
                if m:
                    cur_sym = m.group(1)
                    if line.rstrip().endswith('{'):
                        cur = [line]
                    else:
                        items[cur_sym] = line
                        order.append(cur_sym)
                    continue
                m = SYMNAME.search(line)
                if m:
                    sym = 'op:' + m.group(1)
                    if line.rstrip().endswith('{') or line.rstrip().endswith('({'):
                        cur_sym = sym
                        cur = [line]
                    else:
                        items[sym] = line
                        order.append(sym)
    return items


def level1(items):
    out = {}
    for sym, text in items.items():
        t = SYMREF.sub(lambda m: '@' + base(m.group(1)), text)
        t = SYMNAME.sub(lambda m: 'sym_name = "' + base(m.group(1)) + '"', t)
        out[sym] = t
    return out


def level2(items, l1):
    h1 = {s: h(t) for s, t in l1.items()}
    out = {}
    for sym, text in items.items():
        t = SYMREF.sub(lambda m: '@' + base(m.group(1)) + '{' + h1.get(m.group(1), '-') + '}'
                       if m.group(1) != sym else '@SELF', text)
        t = SYMNAME.sub(lambda m: 'sym_name = "' + base(m.group(1)) + '"', t)
        out[sym] = t
    return out


def compare(itemsA, itemsB, lA, lB):
    gA = collections.defaultdict(list)
    gB = collections.defaultdict(list)
    for s, t in lA.items():
        gA[base(s)].append((t, s))
    for s, t in lB.items():
        gB[base(s)].append((t, s))
    changedA, changedB = [], []
    for g in set(gA) | set(gB):
        ca = collections.Counter(t for t, _ in gA.get(g, []))
        cb = collections.Counter(t for t, _ in gB.get(g, []))
        da = ca - cb
        db = cb - ca
        if not da and not db:
            continue
        for t, s in gA.get(g, []):
            if da[t] > 0:
                da[t] -= 1
                changedA.append(s)
        for t, s in gB.get(g, []):
            if db[t] > 0:
                db[t] -= 1
                changedB.append(s)
    return changedA, changedB


def module_of(sym, mods):
    s = sym[3:] if sym.startswith('op:') else sym
    if s.startswith('__eco_caf$'):
        s = s[len('__eco_caf$'):]
    best = ''
    for m in mods:
        if s.startswith(m + '_') and len(m) > len(best):
            best = m
    return best or '?'


LAMBDA = re.compile(r'_lambda_\d+|^_tail_|mono_inline_')


def lambda_homes(items, mods):
    """Lambdas are named after the entry module; attribute each lambda/_tail_ function to the
    module of the nearest non-lambda function that references it (BFS over references)."""
    refs = collections.defaultdict(set)   # callee -> referrers
    for sym, text in items.items():
        for m in SYMREF.finditer(text):
            if m.group(1) != sym:
                refs[m.group(1)].add(sym)
    home = {}
    def resolve(sym):
        if sym in home:
            return home[sym]
        seen = {sym}; frontier = [sym]
        while frontier:
            nxt = []
            for x in sorted(frontier):
                for r in sorted(refs.get(x, ())):
                    if r in seen:
                        continue
                    seen.add(r)
                    if not LAMBDA.search(r.split('$')[0] if not r.startswith('op:') else r):
                        home[sym] = module_of(r, mods)
                        return home[sym]
                    nxt.append(r)
            frontier = nxt
        home[sym] = module_of(sym, mods)
        return home[sym]
    return resolve


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('a'); ap.add_argument('b')
    ap.add_argument('--modules')
    ap.add_argument('--json')
    ap.add_argument('--dump-dir')
    a = ap.parse_args()
    iA, iB = parse(a.a), parse(a.b)
    mods = []
    if a.modules:
        mods = [l.strip().replace('.', '_') for l in open(a.modules) if l.strip()]
    res = {'itemsA': len(iA), 'itemsB': len(iB),
           'linesA': sum(t.count('\n') for t in iA.values()), 'linesB': sum(t.count('\n') for t in iB.values())}
    l1A, l1B = level1(iA), level1(iB)
    resA, resB = lambda_homes(iA, mods), lambda_homes(iB, mods)
    homeA = lambda s: resA(s) if LAMBDA.search(s) else module_of(s, mods)
    homeB = lambda s: resB(s) if LAMBDA.search(s) else module_of(s, mods)
    for lvl, (lA, lB) in (('L1', (l1A, l1B)), ('L2', (level2(iA, l1A), level2(iB, l1B)))):
        cA, cB = compare(iA, iB, lA, lB)
        groups = {base(s) for s in cA} | {base(s) for s in cB}
        modsA = collections.Counter(homeA(s) for s in cA)
        modsB = collections.Counter(homeB(s) for s in cB)
        res[lvl] = {
            'changedA': len(cA), 'changedB': len(cB), 'groups': len(groups),
            'linesA': sum(iA[s].count('\n') for s in cA), 'linesB': sum(iB[s].count('\n') for s in cB),
            'modules': len(set(modsA) | set(modsB)),
            'byModule': {m: [modsA.get(m, 0), modsB.get(m, 0)] for m in sorted(set(modsA) | set(modsB))},
            'groupList': sorted(groups),
        }
        if a.dump_dir and lvl == 'L1':
            os.makedirs(a.dump_dir, exist_ok=True)
            with open(os.path.join(a.dump_dir, 'A.txt'), 'w') as f:
                for s in sorted(cA, key=base):
                    f.write('=== ' + base(s) + ' :: ' + s + '\n' + iA[s])
            with open(os.path.join(a.dump_dir, 'B.txt'), 'w') as f:
                for s in sorted(cB, key=base):
                    f.write('=== ' + base(s) + ' :: ' + s + '\n' + iB[s])
    summ = {k: v for k, v in res.items() if k not in ('L1', 'L2')}
    for lvl in ('L1', 'L2'):
        summ[lvl] = {k: v for k, v in res[lvl].items() if k not in ('byModule', 'groupList')}
    print(json.dumps(summ, indent=1))
    if a.json:
        json.dump(res, open(a.json, 'w'), indent=1)


main()
