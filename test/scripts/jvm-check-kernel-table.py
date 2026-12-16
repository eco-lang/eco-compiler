#!/usr/bin/env python3
"""Checks the JVM kernel binding table's module rows against the libraries and the jar
(plans/jvm-source-layout-and-build.md D3, step 5; JVM_KERN_001).

Eco_Kernel_<Module>_<name> binds to eco.kernel.<lib>.<Module>, where <lib> is the package of the library
that owns <Module> (eco/kernel -> eco, eco/system -> system, eco/experimental -> experimental), by the
module rows of kernelBindingRules in runtime/src/codegen/jvm/JvmSymbols.cpp. Three other places carry
the same table: test/scripts/jvm-check-kernel-abi.sh, test/scripts/jvm-e2e/report.js and
this script's reading of the libraries. The check fails when:
  1. a module a library's Elm sources import (`import Eco.Kernel.<Module>`) is in no row, or in the
     row of another library's package, or a row lists a module no library imports;
  2. the table in jvm-check-kernel-abi.sh or report.js differs from JvmSymbols.cpp's;
  3. a row names a class the jar does not have (eco/kernel/<lib>/<Module>.class), or a class in
     eco/kernel/{eco,system,experimental}/ is named like a module of another package's row.

Usage: test/scripts/jvm-check-kernel-table.py [jar]
  jar   default $ECO_JVM_CLASSPATH, else build/jvm/eco-runtime.jar
Prints each problem and exits 1 if there is any; exits 2 when an input is missing; exits 0 when clean.
"""
import os, re, sys, zipfile

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
LIBS = {'eco': 'eco-kernel', 'system': 'system-kernel', 'experimental': 'experimental-kernel'}


def die(msg):
    print('jvm-check-kernel-table: ' + msg, file=sys.stderr)
    sys.exit(2)


def read(rel):
    try:
        with open(os.path.join(ROOT, rel), encoding='utf-8') as f:
            return f.read()
    except OSError as e:
        die('cannot read %s: %s' % (rel, e))


def cpp_table():
    s = read('runtime/src/codegen/jvm/JvmSymbols.cpp')
    body = s[s.index('kernelBindingRules() {'):]
    body = body[:body.index('return rules;')]
    body = re.sub(r'//[^\n]*', '', body)
    rows = {}
    for m in re.finditer(r'\{"Eco_Kernel_",\s*"eco/kernel/(\w+)/",\s*"",\s*"",\s*\{([^}]*)\}\}', body):
        rows[m.group(1)] = set(re.findall(r'"(\w+)"', m.group(2)))
    if not rows:
        die('no Eco_Kernel_ module rows found in JvmSymbols.cpp kernelBindingRules')
    return rows


def awk_table():
    s = read('test/scripts/jvm-check-kernel-abi.sh')
    rows = {}
    for m in re.finditer(r'n = split\("((?:[^"\\]|\\\n|"\s*\\\n\s*")*)", m, " "\)\n\s*for \(i = 1; i <= n; i\+\+\) '
                         r'ecoPkg\[m\[i\]\] = "eco\.kernel\.(\w+)\."', s):
        names = re.sub(r'"\s*\\\n\s*"', '', m.group(1))
        rows[m.group(2)] = set(names.split())
    return rows


def js_table():
    s = read('test/scripts/jvm-e2e/report.js')
    body = s[s.index('const ECO_MODULE_PACKAGE'):]
    body = body[:body.index(']);')]
    rows = {}
    for m in re.finditer(r"\.\.\.\[([^\]]*)\]\.map\(\(m\) => \[m, 'eco\.kernel\.(\w+)\.'\]\)", body):
        rows[m.group(2)] = set(re.findall(r"'(\w+)'", m.group(1)))
    return rows


def library_modules():
    rows = {}
    for pkg, folder in LIBS.items():
        mods = set()
        src = os.path.join(ROOT, folder, 'src')
        if not os.path.isdir(src):
            die('no library sources at %s' % src)
        for d, _, fs in os.walk(src):
            for fn in fs:
                if fn.endswith('.elm'):
                    with open(os.path.join(d, fn), encoding='utf-8') as f:
                        mods.update(re.findall(r'^import Eco\.Kernel\.(\w+)', f.read(), re.M))
        rows[pkg] = mods
    return rows


def main():
    jar = sys.argv[1] if len(sys.argv) > 1 else os.environ.get('ECO_JVM_CLASSPATH') or \
        os.path.join(ROOT, 'build', 'jvm', 'eco-runtime.jar')
    if not os.path.isfile(jar):
        die('no jar at %s (build target jvm-runtime)' % jar)
    problems = []
    table = cpp_table()
    owner = {}
    for pkg, mods in table.items():
        if pkg not in LIBS:
            problems.append('JvmSymbols.cpp: row for package eco.kernel.%s, which is no library\'s' % pkg)
        for m in mods:
            if m in owner:
                problems.append('JvmSymbols.cpp: module %s is in the rows of eco.kernel.%s and eco.kernel.%s'
                                % (m, owner[m], pkg))
            owner[m] = pkg

    # 1. The libraries.
    for pkg, mods in sorted(library_modules().items()):
        for m in sorted(mods):
            if m not in owner:
                problems.append('%s imports Eco.Kernel.%s, which is in no row (JvmSymbols.cpp)' % (LIBS[pkg], m))
            elif owner[m] != pkg:
                problems.append('%s imports Eco.Kernel.%s, whose row is eco.kernel.%s, not eco.kernel.%s'
                                % (LIBS[pkg], m, owner[m], pkg))
        for m in sorted(table.get(pkg, set()) - mods):
            problems.append('JvmSymbols.cpp: eco.kernel.%s row lists %s, which %s does not import'
                            % (pkg, m, LIBS[pkg]))

    # 2. The copies.
    for name, copy in (('jvm-check-kernel-abi.sh', awk_table()), ('jvm-e2e/report.js', js_table())):
        if copy != table:
            for pkg in sorted(set(copy) | set(table)):
                a, b = table.get(pkg, set()), copy.get(pkg, set())
                if a != b:
                    problems.append('%s: eco.kernel.%s row differs from JvmSymbols.cpp (only there: %s; only here: %s)'
                                    % (name, pkg, ' '.join(sorted(a - b)) or '-', ' '.join(sorted(b - a)) or '-'))

    # 3. The jar.
    with zipfile.ZipFile(jar) as z:
        classes = set(n[:-len('.class')] for n in z.namelist() if n.endswith('.class'))
    for pkg, mods in sorted(table.items()):
        for m in sorted(mods):
            if 'eco/kernel/%s/%s' % (pkg, m) not in classes:
                problems.append('%s: no class eco/kernel/%s/%s for the row\'s module %s' % (os.path.basename(jar), pkg, m, m))
    for c in sorted(classes):
        p = re.fullmatch(r'eco/kernel/(eco|system|experimental)/(\w+)', c)
        if p and p.group(2) in owner and owner[p.group(2)] != p.group(1):
            problems.append('%s: class %s is named like module %s, whose row is eco.kernel.%s'
                            % (os.path.basename(jar), c, p.group(2), owner[p.group(2)]))

    if problems:
        for p in problems:
            print(p)
        print('jvm-check-kernel-table: %d problem(s)' % len(problems), file=sys.stderr)
        sys.exit(1)
    print('jvm-check-kernel-table: OK (%d modules in %d rows, three copies agree, every class in the jar)'
          % (len(owner), len(table)))


if __name__ == '__main__':
    main()
