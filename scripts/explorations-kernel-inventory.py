#!/usr/bin/env python3
"""Inventory of the elm-explorations kernel functions: for each one, whether it is implemented
natively and on the JVM, and what design_docs/elm_kernel_functions.csv says about it
(plans/eco-0.3.0-elm-explorations-01-kernel-folder-and-wiring.md, step 11).

The kernel functions are read from the packages' Elm sources, never from a build: every
`Elm.Kernel.<Module>.<name>` in a package's src/**/*.elm whose <Module> has a JS kernel file
src/Elm/Kernel/<Module>.js in the same package (so references to core kernels, such as
Elm.Kernel.Debug.toString in test's Test/Internal.elm, are not counted). The JS file must define
`_<Module>_<name>` (as a `var` or a `function`); a reference it does not define is reported.

For each function:
  native  `Elm_Kernel_<Module>_<name>(` is defined in elm-explorations-kernel/src/**/*.cpp; with
          --build <dir>, `nm` must also find it as a `T` symbol of
          <dir>/elm-explorations-kernel/libElmExplorations_<Module>.a.
  jvm     an elm-explorations row of kernelBindingRules() (runtime/src/codegen/jvm/JvmSymbols.cpp)
          lists <Module> under the package's Java package, and
          elm-explorations-kernel/jvm/src/eco/kernel/explorations/<jpkg>/<Module>.java declares a
          `public static` method <name> (<name>_ for a Java reserved word, as JvmSymbols.cpp's
          kernelMethodName does).
  csv     the function's row in design_docs/elm_kernel_functions.csv: its Visibility. A row that
          is missing, or that says `C++ Export` yes for a function with no native definition, or
          no (or a deny-all Visibility) for one that has it, disagrees.

Usage: scripts/explorations-kernel-inventory.py [--packages <dir>] [--build <dir>] [--allow-missing]
  --packages  eco's package cache; default $ECO_HOME (else ~/.eco)/<version>/packages, the version
              being Compiler.Elm.Version.compiler (compiler/src/Compiler/Elm/Version.elm).
  --build     a build directory whose archives are checked with nm as well.
  --allow-missing  report functions missing natively or on the JVM without failing (while the
              series is in progress). Disagreeing CSV rows and JS mismatches still fail.
Prints one line per function (package, Module.name, native, jvm, csv), then per-package totals.
Exits 1 if a function is missing natively or on the JVM (unless --allow-missing), a CSV row
disagrees or a reference is not defined by its JS file; 2 if an input is missing; else 0.
"""
import argparse
import csv
import os
import re
import subprocess
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
KERNEL_DIR = os.path.join(ROOT, 'elm-explorations-kernel')

# The packages (plans/eco-0.3.0-elm-explorations-01-kernel-folder-and-wiring.md W6) and their Java
# packages (W4).
PACKAGES = [
    ('linear-algebra', '1.0.3', 'linearalgebra'),
    ('webgl', '1.1.3', 'webgl'),
    ('test', '2.2.1', 'test'),
    ('markdown', '1.0.0', 'markdown'),
    ('benchmark', '1.0.2', 'benchmark'),
]

# JLS 3.9 reserved keywords, `_` and the literals (JvmSymbols.cpp isJavaReservedWord).
JAVA_RESERVED = set((
    'abstract assert boolean break byte case catch char class const continue default do double else enum '
    'extends final finally float for goto if implements import instanceof int interface long native new '
    'package private protected public return short static strictfp super switch synchronized this throw '
    'throws transient try void volatile while _ true false null').split())


def die(msg):
    print('explorations-kernel-inventory: ' + msg, file=sys.stderr)
    sys.exit(2)


def read(path):
    try:
        with open(path, encoding='utf-8') as f:
            return f.read()
    except OSError as e:
        die('cannot read %s: %s' % (path, e))


def default_packages():
    src = read(os.path.join(ROOT, 'compiler', 'src', 'Compiler', 'Elm', 'Version.elm'))
    m = re.search(r'^compiler =\s*\n\s*Version (\d+) (\d+) (\d+)', src, re.M)
    if not m:
        die('cannot read Compiler.Elm.Version.compiler from compiler/src/Compiler/Elm/Version.elm')
    home = os.environ.get('ECO_HOME') or os.path.join(os.path.expanduser('~'), '.eco')
    return os.path.join(home, '.'.join(m.groups()), 'packages')


def walk(top, suffix):
    for d, dirs, fs in os.walk(top):
        dirs.sort()
        for fn in sorted(fs):
            if fn.endswith(suffix):
                yield os.path.join(d, fn)


def package_functions(pkg_dir):
    """[(Module, name)] of the package's kernel functions, and the JS mismatches."""
    src = os.path.join(pkg_dir, 'src')
    kernel_js = os.path.join(src, 'Elm', 'Kernel')
    refs = set()
    for path in walk(src, '.elm'):
        refs.update(re.findall(r'\bElm\.Kernel\.([A-Z]\w*)\.([a-z]\w*)', read(path)))
    funcs, problems = [], []
    js_cache = {}
    for mod, name in sorted(refs):
        js = os.path.join(kernel_js, mod + '.js')
        if not os.path.isfile(js):
            continue  # a kernel of another package (elm/core's Debug, ...)
        if mod not in js_cache:
            js_cache[mod] = read(js)
        sym = re.escape('_%s_%s' % (mod, name))
        if not re.search(r'^\s*(?:var\s+%s\s*=|function\s+%s\s*\()' % (sym, sym), js_cache[mod], re.M):
            problems.append('%s: Elm.Kernel.%s.%s is referenced but %s.js does not define _%s_%s'
                            % (os.path.basename(os.path.dirname(pkg_dir)), mod, name, mod, mod, name))
        funcs.append((mod, name))
    return funcs, problems


def native_definitions():
    defined = set()
    src = os.path.join(KERNEL_DIR, 'src')
    for path in walk(src, '.cpp'):
        for mod, name in re.findall(r'\bElm_Kernel_([A-Z][A-Za-z0-9]*)_(\w+)\s*\(', read(path)):
            defined.add((mod, name))
    return defined


def archive_symbols(build, mod, cache):
    if mod in cache:
        return cache[mod]
    lib = os.path.join(build, 'elm-explorations-kernel', 'libElmExplorations_%s.a' % mod)
    syms = set()
    if os.path.isfile(lib):
        out = subprocess.run(['nm', '-g', '--defined-only', lib], capture_output=True, text=True).stdout
        for line in out.splitlines():
            parts = line.split()
            if len(parts) == 3 and parts[1] == 'T':
                syms.add(parts[2])
    cache[mod] = syms
    return syms


def jvm_rows():
    """Module -> Java package of the elm-explorations rows of kernelBindingRules()."""
    s = read(os.path.join(ROOT, 'runtime', 'src', 'codegen', 'jvm', 'JvmSymbols.cpp'))
    body = s[s.index('kernelBindingRules() {'):]
    body = body[:body.index('return rules;')]
    body = re.sub(r'//[^\n]*', '', body)
    rows = {}
    for m in re.finditer(r'\{"Elm_Kernel_",\s*"eco/kernel/explorations/(\w+)/",\s*"",\s*"",\s*\{([^}]*)\}\}', body):
        for mod in re.findall(r'"(\w+)"', m.group(2)):
            rows[mod] = m.group(1)
    return rows


def java_methods(jpkg, mod, cache):
    key = (jpkg, mod)
    if key not in cache:
        path = os.path.join(KERNEL_DIR, 'jvm', 'src', 'eco', 'kernel', 'explorations', jpkg, mod + '.java')
        names = set()
        if os.path.isfile(path):
            for m in re.finditer(r'\bpublic\s+(?:final\s+)?static\s+(?:final\s+)?[\w.<>\[\], ?]+?\s+(\w+)\s*\(',
                                 read(path)):
                names.add(m.group(1))
        cache[key] = names
    return cache[key]


def csv_rows():
    path = os.path.join(ROOT, 'design_docs', 'elm_kernel_functions.csv')
    try:
        with open(path, encoding='utf-8', newline='') as f:
            return {r['Kernel Function']: r for r in csv.DictReader(f)}
    except OSError as e:
        die('cannot read %s: %s' % (path, e))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--packages', default=None)
    ap.add_argument('--build', default=None)
    ap.add_argument('--allow-missing', action='store_true')
    args = ap.parse_args()
    packages = args.packages or default_packages()
    if args.build and not os.path.isdir(args.build):
        die('no build directory at %s' % args.build)

    native = native_definitions()
    rows = jvm_rows()
    table = csv_rows()
    nm_cache, java_cache = {}, {}
    problems, missing = [], 0
    lines, totals = [], []

    for elm_pkg, version, jpkg in PACKAGES:
        pkg_dir = os.path.join(packages, 'elm-explorations', elm_pkg, version)
        if not os.path.isdir(os.path.join(pkg_dir, 'src')):
            die('elm-explorations/%s %s is not in the package cache (no %s); build test/elm-explorations '
                'once (cmake --build build --target check with TEST_FILTER=elm-explorations), which '
                'downloads it' % (elm_pkg, version, pkg_dir))
        funcs, js_problems = package_functions(pkg_dir)
        problems.extend(js_problems)
        n_native = n_jvm = n_csv = 0
        for mod, name in funcs:
            symbol = 'Elm_Kernel_%s_%s' % (mod, name)
            has_native = (mod, name) in native
            if has_native and args.build and symbol not in archive_symbols(args.build, mod, nm_cache):
                has_native = False
                problems.append('%s is defined in elm-explorations-kernel/src but not a T symbol of '
                                'libElmExplorations_%s.a in %s' % (symbol, mod, args.build))
            method = name + '_' if name in JAVA_RESERVED else name
            row_pkg = rows.get(mod)
            if row_pkg is not None and row_pkg != jpkg:
                problems.append('JvmSymbols.cpp: module %s of elm-explorations/%s is in the row of '
                                'eco.kernel.explorations.%s, not %s' % (mod, elm_pkg, row_pkg, jpkg))
            has_jvm = row_pkg == jpkg and method in java_methods(jpkg, mod, java_cache)

            key = 'Elm.Kernel.%s.%s' % (mod, name)
            row = table.get(key)
            if row is None:
                csv_status = 'no-row'
                problems.append('elm_kernel_functions.csv: no row for %s' % key)
            else:
                vis = row['Visibility']
                csv_status = vis
                if row['Package'] != 'elm-explorations/' + elm_pkg:
                    problems.append('elm_kernel_functions.csv: %s has Package %s, not elm-explorations/%s'
                                    % (key, row['Package'], elm_pkg))
                if has_native and (row['C++ Export'] != 'yes' or vis.startswith('deny-all')):
                    problems.append('elm_kernel_functions.csv: %s exists natively but its row says C++ Export %s, '
                                    'Visibility %s' % (key, row['C++ Export'], vis))
                elif not has_native and row['C++ Export'] == 'yes':
                    problems.append('elm_kernel_functions.csv: %s says C++ Export yes but has no native definition'
                                    % key)
                else:
                    n_csv += 1
            if not has_native or not has_jvm:
                missing += 1
            n_native += has_native
            n_jvm += has_jvm
            lines.append((elm_pkg, '%s.%s' % (mod, name), 'native' if has_native else 'MISSING',
                          'jvm' if has_jvm else 'MISSING', csv_status))
        totals.append((elm_pkg, len(funcs), n_native, n_jvm, n_csv))

    w = [max(len(l[i]) for l in lines) if lines else 0 for i in range(4)]
    for l in lines:
        print('  '.join(l[i].ljust(w[i]) for i in range(4)) + '  ' + l[4])
    print()
    total = [0, 0, 0, 0]
    for elm_pkg, n, nn, nj, nc in totals:
        print('%-16s %4d functions, %4d native, %4d jvm, %4d csv rows agree' % (elm_pkg, n, nn, nj, nc))
        total = [a + b for a, b in zip(total, (n, nn, nj, nc))]
    print('%-16s %4d functions, %4d native, %4d jvm, %4d csv rows agree' % ('total', *total))

    for p in problems:
        print(p, file=sys.stderr)
    failed = bool(problems) or (missing and not args.allow_missing)
    if missing:
        print('explorations-kernel-inventory: %d function(s) missing natively or on the JVM%s'
              % (missing, ' (allowed)' if args.allow_missing else ''), file=sys.stderr)
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
