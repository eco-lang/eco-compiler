#!/usr/bin/env python3
"""Checks the solver's order counters for the order-shuffle gate (test/scripts/check-order-shuffle.sh;
plans/incremental-front-end-05-skip-global-phase.md, step M-1).

    order-shuffle-counters.py LIST

LIST names one file per line, each holding the `NAMES` line of one compile's `--stats`. Every counter of
MUST_BE_ZERO that a line has must be 0. The sd... counters are only there when the compile ran with
`test.staleCheck` (Compiler.Monomorphize.Solver.StaleCheck, whose module comment says what each counts), so files
of the default configuration (`*.base.stats`) are held to the others alone; every other file must have them.

Prints the totals and every file that fails; exit 0 iff none does.
"""
import re
import sys

ALWAYS = {
    'retranslations': 'a spec translated again (MONO_040); only a spec budget allows it',
    'mergeTies': 'two specs with one sort key in mergeConvergedSpecs',
    'tieEqual': 'two members with one token in the recursion tie of a demand',
}
STALE = {
    'sdRetransChecked': 'specs translated more than once, from the log',
    'sdMultiIn': 'specs translated from two stored types',
    'sdGrew': 'stored types that grew after a translation read them',
    'sdEndUncSup': 'demands of a superseded translation no final demand covers',
    'sdEndUncDead': 'demands of an unreachable translation no final demand covers',
    'sdEndNoFinal': 'reachable specs no final translation demands',
    'sdSupOnlyLive': 'reachable specs only a superseded translation demands',
    'sdSccCand': 'reachable specs whose Int only their own cycle justifies',
    'sdInNotKey': 'specs translated from a type with another key than their own',
    'sdSetCand': 'reachable specs whose lambda sets only their own cycle justifies',
    'sdDemandNotKey': 'specs demanded at a type with another key than their own',
}
FIELD = re.compile(r'(\w+)=(-?\d+)')


def main():
    args = sys.argv[1:]
    if len(args) != 1:
        sys.exit(__doc__)
    with open(args[0], encoding='utf-8') as f:
        files = f.read().split()
    totals = dict.fromkeys(list(ALWAYS) + list(STALE), 0)
    bad = []
    for path in files:
        with open(path, encoding='utf-8') as f:
            fields = {k: int(v) for k, v in FIELD.findall(f.read())}
        want = list(ALWAYS) + ([] if path.endswith('.base.stats') else list(STALE))
        missing = [k for k in want if k not in fields]
        nonzero = ['%s=%d' % (k, fields[k]) for k in want if fields.get(k, 0) != 0]
        for k in want:
            totals[k] += fields.get(k, 0)
        if missing or nonzero:
            bad.append((path, nonzero + ['no ' + k for k in missing]))
    print('solver order counters over %d compiles (all must be 0): %s'
          % (len(files), ' '.join('%s=%d' % kv for kv in totals.items())))
    for path, what in bad[:40]:
        print('  %s: %s' % (path, ' '.join(what)))
    for k, n in totals.items():
        if n:
            print('  %s: %s' % (k, ALWAYS.get(k) or STALE[k]))
    if not files:
        print('  no statistics found')
    sys.exit(1 if bad or not files else 0)


if __name__ == '__main__':
    main()
