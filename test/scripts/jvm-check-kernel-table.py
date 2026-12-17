#!/usr/bin/env python3
"""Checks the JVM kernel binding table's module rows against the libraries and the jar
(plans/jvm-source-layout-and-build.md D3, step 5; JVM_KERN_001).

Eco_Kernel_<Module>_<name> binds to eco.kernel.<lib>.<Module>, where <lib> is the package of the library
that owns <Module> (eco/kernel -> eco, eco/system -> system, eco/experimental -> experimental, eco/test -> test), by the
module rows of kernelBindingRules in runtime/src/codegen/jvm/JvmSymbols.cpp. Three other places carry
the same table: test/scripts/jvm-check-kernel-abi.sh, test/scripts/jvm-e2e/report.js and
this script's reading of the libraries. The check fails when:
  1. a module a library's Elm sources import (`import Eco.Kernel.<Module>`) is in no row, or in the
     row of another library's package, or a row lists a module no library imports;
  2. the table in jvm-check-kernel-abi.sh or report.js differs from JvmSymbols.cpp's;
  3. a row names a class the jar does not have (eco/kernel/<lib>/<Module>.class), or a class in
     eco/kernel/{eco,system,experimental,test}/ is named like a module of another package's row.

The prefix Elm_Kernel_ has the same kind of module rows for the elm-explorations kernels
(elm-explorations-kernel/, plans/eco-0.3.0-elm-explorations-01-kernel-folder-and-wiring.md W4):
Elm_Kernel_<Module>_<name> of a listed module binds to eco.kernel.explorations.<jpkg>.<Module>, every
other Elm_Kernel_ module to eco.kernel.elm.<Module> through the catch-all row (no module list). The
check also fails when:
  4. there is not exactly one Elm_Kernel_ catch-all, an Elm_Kernel_ row other than it has an empty
     module list or a package other than eco/kernel/explorations/<jpkg>/ (jpkg one of linearalgebra,
     webgl, test, markdown, benchmark), or comes after it, or a module is in two rows;
  5. a listed module has no `Elm.Kernel.<Module>` reference in its Elm package's sources (read from
     the eco package cache, $ECO_HOME or ~/.eco, under the version of compiler/src/Compiler/Elm/
     Version.elm; a package not in the cache is skipped with a note);
  6. the explorations tables of jvm-check-kernel-abi.sh or report.js differ from JvmSymbols.cpp's;
  7. a listed module has no class eco/kernel/explorations/<jpkg>/<Module> in the jar, or a class in
     eco/kernel/explorations/<jpkg>/ is named like a module of another package's row.

Usage: test/scripts/jvm-check-kernel-table.py [jar]
  jar   default $ECO_JVM_CLASSPATH, else build/jvm/eco-runtime.jar
Prints each problem and exits 1 if there is any; exits 2 when an input is missing; exits 0 when clean.
"""
import os, re, sys, zipfile

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
LIBS = {'eco': 'eco-kernel', 'system': 'system-kernel', 'experimental': 'experimental-kernel',
        'test': 'eco-test/package'}
# The elm-explorations Java packages and the Elm package each one implements.
EXPLORATIONS = {'linearalgebra': 'linear-algebra', 'webgl': 'webgl', 'test': 'test', 'markdown': 'markdown',
                'benchmark': 'benchmark'}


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


def cpp_elm_rows():
    """The Elm_Kernel_ rows of kernelBindingRules, in order: (package, fixed_class, modules)."""
    s = read('runtime/src/codegen/jvm/JvmSymbols.cpp')
    body = s[s.index('kernelBindingRules() {'):]
    body = body[:body.index('return rules;')]
    body = re.sub(r'//[^\n]*', '', body)
    return [(m.group(1), m.group(2), re.findall(r'"(\w+)"', m.group(4)))
            for m in re.finditer(r'\{"Elm_Kernel_",\s*"([^"]*)",\s*"([^"]*)",\s*"([^"]*)",\s*\{([^}]*)\}\}', body)]


def awk_explorations_table():
    s = read('test/scripts/jvm-check-kernel-abi.sh')
    rows = {}
    for m in re.finditer(r'^\s*n = split\("((?:[^"\\]|\\\n|"\s*\\\n\s*")*)", m, " "\)\n\s*for \(i = 1; i <= n; i\+\+\) '
                         r'explPkg\[m\[i\]\] = "eco\.kernel\.explorations\.(\w+)\."', s, re.M):
        names = re.sub(r'"\s*\\\n\s*"', '', m.group(1))
        rows.setdefault(m.group(2), set()).update(names.split())
    return rows


def js_explorations_table():
    s = read('test/scripts/jvm-e2e/report.js')
    body = s[s.index('const EXPLORATIONS_MODULE_PACKAGE'):]
    body = body[:body.index(']);')]
    rows = {}
    for m in re.finditer(r"\.\.\.\[([^\]]*)\]\.map\(\(m\) => \[m, 'eco\.kernel\.explorations\.(\w+)\.'\]\)", body):
        rows.setdefault(m.group(2), set()).update(re.findall(r"'(\w+)'", m.group(1)))
    return rows


def package_root():
    """The eco package cache: $ECO_HOME (else ~/.eco)/<Compiler.Elm.Version.compiler>/packages."""
    m = re.search(r'^compiler =\s*\n\s*Version (\d+) (\d+) (\d+)', read('compiler/src/Compiler/Elm/Version.elm'), re.M)
    if not m:
        die('cannot read Compiler.Elm.Version.compiler from compiler/src/Compiler/Elm/Version.elm')
    home = os.environ.get('ECO_HOME') or os.path.join(os.path.expanduser('~'), '.eco')
    return os.path.join(home, '.'.join(m.groups()), 'packages')


def explorations_references(elm_pkg):
    """The kernel modules the newest cached version of elm-explorations/<elm_pkg> references
    (`Elm.Kernel.<Module>.` in its .elm sources), or None when the package is not in the cache."""
    d = os.path.join(package_root(), 'elm-explorations', elm_pkg)
    if not os.path.isdir(d):
        return None
    versions = sorted((v for v in os.listdir(d) if re.fullmatch(r'\d+\.\d+\.\d+', v)),
                      key=lambda v: tuple(int(x) for x in v.split('.')))
    if not versions:
        return None
    mods = set()
    for dd, _, fs in os.walk(os.path.join(d, versions[-1], 'src')):
        for fn in fs:
            if fn.endswith('.elm'):
                with open(os.path.join(dd, fn), encoding='utf-8') as f:
                    mods.update(re.findall(r'\bElm\.Kernel\.(\w+)\.', f.read()))
    return mods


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

    # 4. The Elm_Kernel_ rows: one catch-all, last; every other row an explorations package with modules.
    elm_rows = cpp_elm_rows()
    catch_all = [i for i, (pkg, fixed, mods) in enumerate(elm_rows) if not mods]
    if len(catch_all) != 1 or elm_rows[catch_all[0]][0] != 'eco/kernel/elm/':
        problems.append('JvmSymbols.cpp: expected exactly one Elm_Kernel_ row without a module list, to '
                        'eco/kernel/elm/ (found %d)' % len(catch_all))
    expl = {}
    expl_owner = {}
    for i, (pkg, fixed, mods) in enumerate(elm_rows):
        if not mods:
            continue
        m = re.fullmatch(r'eco/kernel/explorations/(\w+)/', pkg)
        if not m or fixed or m.group(1) not in EXPLORATIONS:
            problems.append('JvmSymbols.cpp: Elm_Kernel_ row to "%s" is not an elm-explorations row '
                            '(eco/kernel/explorations/<jpkg>/, jpkg one of %s)' % (pkg + fixed, ', '.join(EXPLORATIONS)))
            continue
        if catch_all and i > catch_all[0]:
            problems.append('JvmSymbols.cpp: the Elm_Kernel_ row of eco.kernel.explorations.%s comes after the '
                            'catch-all, so it never matches' % m.group(1))
        for mod in mods:
            if mod in expl_owner:
                problems.append('JvmSymbols.cpp: module %s is in the Elm_Kernel_ rows of eco.kernel.explorations.%s '
                                'and eco.kernel.explorations.%s' % (mod, expl_owner[mod], m.group(1)))
            expl_owner[mod] = m.group(1)
        expl.setdefault(m.group(1), set()).update(mods)

    # 5. The Elm packages.
    for jpkg, mods in sorted(expl.items()):
        refs = explorations_references(EXPLORATIONS[jpkg])
        if refs is None:
            print('jvm-check-kernel-table: note: elm-explorations/%s is not in %s; its row is not checked '
                  'against the package' % (EXPLORATIONS[jpkg], package_root()))
            continue
        for mod in sorted(mods - refs):
            problems.append('JvmSymbols.cpp: eco.kernel.explorations.%s row lists %s, which elm-explorations/%s '
                            'does not reference (Elm.Kernel.%s)' % (jpkg, mod, EXPLORATIONS[jpkg], mod))

    # 6. The explorations copies.
    for name, copy in (('jvm-check-kernel-abi.sh', awk_explorations_table()),
                       ('jvm-e2e/report.js', js_explorations_table())):
        for jpkg in sorted(set(copy) | set(expl)):
            a, b = expl.get(jpkg, set()), copy.get(jpkg, set())
            if a != b:
                problems.append('%s: eco.kernel.explorations.%s table differs from JvmSymbols.cpp (only there: %s; '
                                'only here: %s)' % (name, jpkg, ' '.join(sorted(a - b)) or '-',
                                                    ' '.join(sorted(b - a)) or '-'))

    # 3. The jar (and 7).
    with zipfile.ZipFile(jar) as z:
        classes = set(n[:-len('.class')] for n in z.namelist() if n.endswith('.class'))
    for pkg, mods in sorted(table.items()):
        for m in sorted(mods):
            if 'eco/kernel/%s/%s' % (pkg, m) not in classes:
                problems.append('%s: no class eco/kernel/%s/%s for the row\'s module %s' % (os.path.basename(jar), pkg, m, m))
    for c in sorted(classes):
        p = re.fullmatch(r'eco/kernel/(eco|system|experimental|test)/(\w+)', c)
        if p and p.group(2) in owner and owner[p.group(2)] != p.group(1):
            problems.append('%s: class %s is named like module %s, whose row is eco.kernel.%s'
                            % (os.path.basename(jar), c, p.group(2), owner[p.group(2)]))
    for jpkg, mods in sorted(expl.items()):
        for m in sorted(mods):
            if 'eco/kernel/explorations/%s/%s' % (jpkg, m) not in classes:
                problems.append('%s: no class eco/kernel/explorations/%s/%s for the row\'s module %s'
                                % (os.path.basename(jar), jpkg, m, m))
    for c in sorted(classes):
        p = re.fullmatch(r'eco/kernel/explorations/(\w+)/(\w+)', c)
        if p and p.group(2) in expl_owner and expl_owner[p.group(2)] != p.group(1):
            problems.append('%s: class %s is named like module %s, whose row is eco.kernel.explorations.%s'
                            % (os.path.basename(jar), c, p.group(2), expl_owner[p.group(2)]))

    if problems:
        for p in problems:
            print(p)
        print('jvm-check-kernel-table: %d problem(s)' % len(problems), file=sys.stderr)
        sys.exit(1)
    print('jvm-check-kernel-table: OK (%d modules in %d rows, %d elm-explorations modules in %d rows, three '
          'copies agree, every class in the jar)' % (len(owner), len(table), len(expl_owner), len(expl)))


if __name__ == '__main__':
    main()
