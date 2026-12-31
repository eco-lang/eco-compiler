#!/usr/bin/env python3
"""The perturbation gate of the read sets (plans/incremental-front-end-05-skip-global-phase.md, S1).

    check-read-set.py --eco <native eco> [--mode optimized|dev] [--out <dir>] [--only <edit>,...] [-v]

Each spec's record names the facts its translation read beside its filing key, with a hash of each
(Compiler.Monomorphize.Solver.ReadSet). This script compiles the program test/read-set/program, applies one
edit at a time, each made to change one kind of fact, compiles again, and compares the two dumps
(`test.loopCheck` 24: the read sets, and every spec translated again reading nothing its record does not name).
For every spec with the same global and filing key in both:

  1. the hash of its read set differs exactly when its record names a fact that the edit changed (or the
     names of its facts differ), so no other record is invalid for it and none that read it is missed;
  2. when the hash is the same, so are its record and the specs it refers to: reusing it would be right.

And for each edit, that it tests what it says: the changed facts are those listed in EDITS, and the specs
listed as readers are in both programs and have another read-set hash. The lists are for optimized mode; in
development mode lambda sets are off, so there are no targets, no kernels by member and only empty
signatures, and an edit's `dev` entry says what is left.

Exit 0 iff every edit passes.
"""
import argparse
import glob
import json
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
P = 'eco/readset/'

# name: why; the edits as (file, old, new); the facts that change; readers whose read set must change; and `dev`.
EDITS = json.load(open(os.path.join(ROOT, 'test', 'read-set', 'edits.json')))


def compile_program(eco, out, mode, home, entry, inject=0):
    """Compiles <out>/src/<entry>, from the package cache `home`, and returns the rows of its dump."""
    rows = os.path.join(out, 'rows')
    cfg = os.path.join(out, 'cfg.json')
    json.dump({'names': {'unitCache': 'off', 'specState': 'off'}, 'test': {'loopCheck': 24, 'inject': inject, 'loopDump': rows}}, open(cfg, 'w'))
    cmd = [eco, 'make', f'src/{entry}', '--text-mlir', '--stats', '--config', cfg, '--kernel-package', 'eco/readset',
           '--local-package', f'eco/kernel={ROOT}/eco-kernel', '--local-package', f'eco/system={ROOT}/system-kernel',
           f'--output={out}/out.mlir']
    if mode == 'optimized':
        cmd.insert(3, '--optimize')
    env = {k: v for k, v in os.environ.items() if not k.startswith('ECO_')}
    env['ECO_HOME'] = home
    with open(os.path.join(out, 'log'), 'w') as log:
        rc = subprocess.run(cmd, cwd=out, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=600).returncode
    if inject:
        return rc != 0 and 'read set: the translation of ' in open(os.path.join(out, 'log'), errors='replace').read()
    if rc != 0:
        text = open(os.path.join(out, 'log'), errors='replace').read()
        at = text.find('read set:')
        raise SystemExit(f'read-set: FAIL: {out}: the compiler exited {rc}: ' + (text[at:at + 300] if at >= 0 else text[-600:]))
    return load(rows)


# The tables of the program in the solver's environment. A translation reads them through an accessor of Engine,
# which checks that the spec's record names the fact (`Engine.ReadGuard`). Read without one: where the facts are
# computed (ReadSet), at a read-back, whose variables were checked when their types were loaded (Store), and after
# the work loop (Monomorphize.pruneGraph). The state file reads no fact for a translation: SpecState writes the
# classes of the variables of a finished node, and SpecCodec gives the fresh variables of a stored item their classes. The definitions file (DefFacts) hashes the kernels' aliases whole
# into its header, writes the classes of the variables of a signature, and lists the kernels for its own guard.
# Monomorphize also hands the free locals of the lambdas to MemberNames, which names the specs after the work loop.
# SpecState also hashes the imports of the whole program (`StoredNames.importsHash`) for the header of the state file, when it writes
# the file and when it compares the header of the last one: a guard on the whole file, and no fact of a translation.
TABLES = r'\benv\.(nodesById|annotationsById|superStatic|kernelAliasArities|lambdaFreeLocals|globalTypeEnv)\b'
UNCHECKED = {'ReadSet.elm': 2, 'Store.elm': 2, 'Monomorphize.elm': 3, 'SpecState.elm': 3, 'SpecCodec.elm': 1, 'DefFacts.elm': 3}


def raw_reads():
    """The files of the solver that read a table of the program more often without an accessor than listed."""
    bad = []
    for path in sorted(glob.glob(os.path.join(ROOT, 'compiler/src/Compiler/Monomorphize/Solver/*.elm'))):
        name = os.path.basename(path)
        lines = [i for i, line in enumerate(open(path), 1) if re.search(TABLES, line)]
        if name != 'Engine.elm' and len(lines) != UNCHECKED.get(name, 0):
            bad.append(f'{name} reads a table of the program at lines {lines}; {UNCHECKED.get(name, 0)} such reads are known')
    return bad


def package_cache():
    return os.path.abspath(os.environ.get('ECO_HOME') or os.path.expanduser('~/.eco'))


def cache_with_own(package, home):
    """Makes `home` a package cache with its own copy of `package`, to be compiled again, and the rest of the real
    one by link; returns the directories of the copies, one for each version of eco and of the package."""
    own = []
    for packages in glob.glob(os.path.join(package_cache(), '*', 'packages')):
        to = os.path.join(home, os.path.relpath(packages, package_cache()))
        os.makedirs(to)
        for entry in os.listdir(packages):
            path = os.path.join(packages, entry)
            if not os.path.isdir(path):
                shutil.copy(path, to)
                continue
            os.mkdir(os.path.join(to, entry))
            for project in os.listdir(path):
                if f'{entry}/{project}' != package:
                    os.symlink(os.path.join(path, project), os.path.join(to, entry, project))
                    continue
                shutil.copytree(os.path.join(path, project), os.path.join(to, entry, project),
                                ignore=shutil.ignore_patterns('*artifacts.dat'))
                own += glob.glob(os.path.join(to, entry, project, '*'))
    if not own:
        raise SystemExit(f'read-set: FAIL: {package} is not in the package cache {package_cache()}')
    return own


def load(path):
    dump = {'fact': {}, 'def': {}, 'read': {}, 'rec': {}}
    for line in open(path, errors='replace'):
        f = line.rstrip('\n').split('\t')
        if f[0] == 'fact':
            dump['fact'][f[1]] = f[2]
        elif f[0] == 'def':
            dump['def'][f[1]] = f[3].split(',')
        elif f[0] == 'read':
            dump['read'][(f[1], f[2])] = (f[3], [n for n in f[4].split(',') if n])
        elif f[0] == 'rec':
            dump['rec'][(f[1], f[2])] = tuple(f[3:])
    return dump


def names(dump, spec):
    """Every fact the record of `spec` names; an accessor's names none."""
    return set(dump['def'].get(spec[0], [])) | set(dump['read'][spec][1])


def short(name):
    return name.replace(P, '')


def judge(name, edit, a, b, mode, verbose):
    bad = []
    changed = {n for n in a['fact'].keys() & b['fact'].keys() if a['fact'][n] != b['fact'][n]}
    both = a['read'].keys() & b['read'].keys()
    differ = set()
    reused = 0
    for spec in sorted(both):
        same_hash = a['read'][spec][0] == b['read'][spec][0]
        if not same_hash:
            differ.add(spec[0])
        na, nb = names(a, spec), names(b, spec)
        expect_same = na == nb and not (na & changed)
        if same_hash != expect_same:
            bad.append(f'{short(spec[0])} {spec[1]}: read-set hash {"same" if same_hash else "differs"}, but its record names '
                       f'{sorted(map(short, na & changed)) or "no changed fact"}')
        if same_hash:
            reused += 1
            # A change of `entry` invalidates every record.
            if a['rec'][spec] != b['rec'][spec] and 'entry' not in changed:
                bad.append(f'WRONG HIT {short(spec[0])} {spec[1]}: same read set, different record')
    want = edit.get('dev', edit) if mode == 'dev' else edit
    got = sorted(map(short, changed))
    if got != sorted(want['facts']):
        bad.append(f'the edit changes {got}, not {sorted(want["facts"])}')
    for r in want['readers']:
        if P + r not in differ:
            bad.append(f'{r}: no spec of it has another read set')
    print(f'{"FAIL" if bad else "ok  "} {mode:9} {name:16} specs in both {len(both)}, another read set {len(both) - reused}, '
          f'reused {reused}, wrong hits {sum(b.startswith("WRONG") for b in bad)}')
    if verbose:
        print('     changed:', ', '.join(got), '\n     another read set:', ', '.join(sorted(map(short, differ))))
    for line in bad[:20]:
        print('     ' + line)
    return not bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--eco', required=True)
    ap.add_argument('--mode', default='optimized', choices=['optimized', 'dev'])
    ap.add_argument('--out', default=os.path.join(ROOT, 'build', 'test', 'read-set'))
    ap.add_argument('--only', default='')
    ap.add_argument('-v', action='store_true')
    args = ap.parse_args()
    out = os.path.join(os.path.abspath(args.out), args.mode)
    if os.path.exists(out):
        os.rename(out, f'{out}.old.{os.getpid()}')
    base_dir = os.path.join(ROOT, 'test', 'read-set', 'program')

    def project(name, edit):
        d = os.path.join(out, name)
        os.makedirs(d)
        shutil.copy(os.path.join(base_dir, 'elm.json'), d)
        shutil.copytree(os.path.join(base_dir, 'src'), os.path.join(d, 'src'))
        home = package_cache()
        for file, old, new in edit.get('edit', []):
            # A file of the program, or <package>:<file> for one of an installed package.
            if file.startswith('new:'):
                open(os.path.join(d, 'src', file[4:]), 'w').write(new)
                continue
            paths = [os.path.join(d, 'src', file)]
            if ':' in file:
                package, file = file.split(':')
                home = os.path.join(d, 'home')
                paths = [os.path.join(own, file) for own in cache_with_own(package, home)]
            for path in paths:
                text = open(path).read()
                if text.count(old) != 1:
                    raise SystemExit(f'read-set: FAIL: edit {name}: its text occurs {text.count(old)} times in {path}')
                open(path, 'w').write(text.replace(old, new))
        return compile_program(args.eco, d, args.mode, home, edit.get('main', 'Main.elm'), edit.get('inject', 0))

    base = project('base', {})
    kinds = sorted({n.split(' ')[0] for n in base['fact']})
    print(f'base: {len(base["read"])} specs, {len(base["fact"])} facts of kinds {", ".join(kinds)}')
    raw = raw_reads()
    print('\n'.join('FAIL ' + line for line in raw) or 'ok   every table of the program is read through an accessor')
    # The check of the reads must be able to fail: with no read logged (`test.inject` 4), one is found.
    caught = project('control', {'inject': 4})
    ok = caught and not raw
    print(f'{"ok  " if caught else "FAIL"} {args.mode:9} control: a read that no record names stops the compiler')
    for name, edit in EDITS.items():
        if args.only and name not in args.only.split(','):
            continue
        ok = judge(name, edit, base, project(name, edit), args.mode, args.v) and ok
    print('read-set: PASS' if ok else 'read-set: FAIL')
    return 0 if ok else 1


sys.exit(main())
