#!/usr/bin/env python3
"""Order-free comparison of front-end MLIR text for the order-shuffle gate
(plans/incremental-front-end-03-order-free-output.md, step B1; test/scripts/check-order-shuffle.sh).

    order-shuffle-compare.py [--allow C1,C2,...] [--list FILE] [--show N] BASE.mlir OTHER.mlir...

Each file is `eco make --text-mlir` output of one program, BASE built with the default configuration and
each OTHER under another variant (a shuffle seed, the probes). Files with the same bytes are equal. For
the others, each module is split into top-level ops (lines beginning with two spaces and a
quote), keyed by `sym_name` (or op name and a hash of the text when it has none), and the ops with
one key are compared. Every op that is missing on one side or differs is reported in one or more
classes, each named after the plan step meant to remove it:

    B2:ssa        only numeric SSA names differ (a lifted lambda's SSA base continuing the function
                  generated before it)
    B2:locals     names from a counter over the whole run (mono_inline$N, mono_cse$N, a copy's x$piN,
                  _kvN, _etaN, $kaN, _h62ar...; Compiler.IR.Mono.StableNames)
    B3:fe         a `_fast_evaluator` target (AbiCloning's layout-group representative)
    B3:cb-lambda  a list/array template's callback lambda (the same representative)
    B4:cb-fwd     a list/array template's callback spec (the kernel forwarder, smallest SpecId)
    B4:fwd        any other reference to a spec that names another spec of the same global (a
                  kernel forwarder picked by smallest SpecId for a call through a local)
    ctor-row      a constructor's function (its body one `eco.construct.custom`) on one side only,
                  with a twin on the other side that differs only in the hash of its symbol: the
                  stored types of constructor rows were joined in SpecId order
                  (`settleCtorRows`; plans/incremental-front-end-05-skip-global-phase.md, step M-1)
    C1:order      the ops both modules have are in a different order (one row per pair). Since part 04
                  step C1 (plans/incremental-front-end-04-mlir-fragment-cache.md) the module is emitted in
                  a canonical unit order, so the order may no longer differ
    other         anything else, including an op on one side only and a difference outside any op

Prints one summary line per pair and the class counts. Exit 0 iff every difference is in an
allowed class (`--allow`, default none).
"""
import hashlib
import re
import sys
from collections import Counter

SYM = re.compile(r'sym_name = "([^"]+)"')
OPNAME = re.compile(r'^  "([^"]+)"')
SSA = re.compile(r'%[0-9]+\b')
LOCALNAME = re.compile(r'%(?:(?:mono_inline\$|mono_cse\$|_kv|_eta|_h62ar|\$ka)[0-9_]*[A-Za-z0-9_$]*|[A-Za-z0-9_$]+\$pi[0-9]+[A-Za-z0-9_$]*)')
FE = re.compile(r'_fast_evaluator = @[^,}\s]+')
TEMPLATE_LAMBDA = re.compile(r'(callee = @)[A-Za-z0-9_$]*_lambda_w?[0-9_]+(?:\$cap)?')
TEMPLATE_SPEC = re.compile(r'("eco\.(?:list|array)\.[a-z_0-9]+"\([^)]*\) <\{.*?callee = @)[A-Za-z0-9_]+_\$_[0-9]+')
SPEC_REF = re.compile(r'(@[A-Za-z0-9_]+_\$_)[0-9]+')
SYM_HASH = re.compile(r'(sym_name = "[A-Za-z0-9_]+_\$_)[0-9]+')


def split_ops(path):
    """The module's top-level ops, by key."""
    ops = {}
    dup = Counter()
    cur = []
    with open(path, encoding='utf-8', errors='replace') as f:
        body = f.read().split('\n')[1:]
    while body and body[-1].strip() in ('', '}'):
        body.pop()

    def flush():
        if not cur:
            return
        text = '\n'.join(cur)
        m = SYM.search(cur[-1]) or SYM.search(cur[0])
        if m:
            key = m.group(1)
        else:
            on = OPNAME.match(cur[0])
            key = (on.group(1) if on else '?') + '#' + hashlib.sha1(text.encode()).hexdigest()[:12]
        dup[key] += 1
        if dup[key] > 1:
            key = key + '~' + str(dup[key])
        ops[key] = text

    for ln in body:
        if ln.startswith('  "') or ln.startswith('  %'):
            flush()
            cur = [ln]
        else:
            cur.append(ln)
    flush()
    return ops


def norm_ssa(text):
    """Renames numeric SSA values in order of first appearance."""
    m = {}

    def sub(mo):
        v = mo.group(0)
        if v not in m:
            m[v] = '%v' + str(len(m))
        return m[v]
    return SSA.sub(sub, text)


def classify(a, b):
    """The classes of a differing pair of ops (see the module comment)."""
    na, nb = norm_ssa(a), norm_ssa(b)
    if na == nb:
        return ['B2:ssa']
    classes = []
    steps = [
        ('B2:locals', lambda t: LOCALNAME.sub('%L', t)),
        ('B3:fe', lambda t: FE.sub('_fast_evaluator = @X', t)),
        ('B3:cb-lambda', lambda t: TEMPLATE_LAMBDA.sub(r'\1@X', t)),
        ('B4:cb-fwd', lambda t: TEMPLATE_SPEC.sub(r'\1@X', t)),
        ('B4:fwd', lambda t: SPEC_REF.sub(r'\1N', t)),
    ]
    for name, f in steps:
        ma, mb = f(na), f(nb)
        if ma == mb:
            classes.append(name)
            return classes
        # Counted when the normalisation removed at least one differing line.
        if len(set(ma.split('\n')) ^ set(mb.split('\n'))) < len(set(na.split('\n')) ^ set(nb.split('\n'))):
            classes.append(name)
        na, nb = ma, mb
    classes.append('other')
    return classes


def first_diff(a, b):
    for x, y in zip(a.split('\n'), b.split('\n')):
        if x != y:
            return '    - ' + x.strip()[:300] + '\n    + ' + y.strip()[:300]
    return '    (line counts differ)'


def compare(base, other):
    """(ops in base, ops in other, [(key, classes, detail)]) between two modules."""
    with open(base, 'rb') as f, open(other, 'rb') as g:
        same = f.read() == g.read()
    if same:
        n = len(split_ops(base))
        return n, n, []
    A, B = split_ops(base), split_ops(other)
    rows = []

    def ctor_twin_key(text):
        """The text of a constructor's function with its symbol's hash masked; None for other ops."""
        body = [ln for ln in text.split('\n') if '"eco.' in ln]
        if len(body) == 2 and '"eco.construct.custom"' in body[0] and '"eco.return"' in body[1]:
            return SYM_HASH.sub(r'\1N', norm_ssa(text))
        return None
    only_a = Counter(ctor_twin_key(A[k]) for k in A if k not in B)
    only_b = Counter(ctor_twin_key(B[k]) for k in B if k not in A)
    for k in sorted(set(A) | set(B)):
        if k not in A or k not in B:
            text, theirs = (A[k], only_b) if k in A else (B[k], only_a)
            twin = ctor_twin_key(text)
            cls = 'ctor-row' if twin is not None and theirs[twin] > 0 else 'other'
            rows.append((k, [cls], 'only in ' + ('base' if k in A else 'other')))
        elif A[k] != B[k]:
            rows.append((k, classify(A[k], B[k]), first_diff(norm_ssa(A[k]), norm_ssa(B[k]))))
    order_a = [k for k in A if k in B]
    order_b = [k for k in B if k in A]
    if order_a != order_b:
        i = next(i for i, (x, y) in enumerate(zip(order_a, order_b)) if x != y)
        rows.append(('<order>', ['C1:order'], '    first difference at op %d: %s / %s' % (i, order_a[i], order_b[i])))
    if not rows:
        rows.append(('<module>', ['other'], '    the bytes differ outside every top-level op'))
    return len(A), len(B), rows


def main():
    args = sys.argv[1:]
    allow, listf, show = set(), None, 0
    while args and args[0].startswith('--'):
        opt = args.pop(0)
        if opt == '--allow':
            allow = set(x for x in args.pop(0).split(',') if x)
        elif opt == '--list':
            listf = args.pop(0)
        elif opt == '--show':
            show = int(args.pop(0))
        else:
            sys.exit('unknown option ' + opt)
    if len(args) < 2:
        sys.exit(__doc__)
    base, others = args[0], args[1:]
    bad = 0
    out = open(listf, 'a') if listf else None
    for other in others:
        na, nb, rows = compare(base, other)
        counts = Counter('+'.join(c) for _, c, _ in rows)
        failing = [r for r in rows if not set(r[1]) <= allow]
        bad += len(failing)
        print('%s vs %s: ops %d/%d, differ %d, not allowed %d' % (base, other, na, nb, len(rows), len(failing)))
        for c, n in counts.most_common():
            print('  %7d  %s' % (n, c))
        for k, c, d in failing[:show]:
            print('  %s [%s]\n%s' % (k, '+'.join(c), d))
        if out:
            for k, c, _ in rows:
                out.write('%s\t%s\t%s\t%s\n' % (base, other, k, '+'.join(c)))
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()
