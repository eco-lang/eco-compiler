#!/usr/bin/env python3
"""Candidate list, config variants, classification and op census for the JVM backend corpus.

Driven by test/scripts/jvm-compile-corpus.sh (plans/jvm-backend-02-profile-and-corpus.md):

  jvm_corpus.py candidates        print "suite<TAB>test" for every test to compile
  jvm_corpus.py configs <dir>     write jvm.json, default.json and the one-switch variants v-*.json
  jvm_corpus.py sample            print the 30-test sample for the variant comparison
  jvm_corpus.py analyse           write test/jvm/manifest.tsv and test/jvm/census/*.tsv
  jvm_corpus.py manifest          rewrite test/jvm/manifest.tsv (v2) from the suites' registration,
                                  keeping each test's G1/G2 gate from the current manifest
  jvm_corpus.py check-manifest    fail when a test program is in no row of the manifest, or a row
                                  names no test program (part of check, full and check-jvm)
  jvm_corpus.py suites            print the suites of test/CMakeLists.txt ELM_TEST_PACKAGES

Manifest v2 (plans/jvm-phase2-03-runner.md step 1), one row per test of every test/<suite>/src:
  suite, test
  gate    G1 | G2 | ''          phase 1's gates (third column, as v1: jvm-lower-corpus.sh reads it),
                                kept so `--gate G1|G2` still selects them
  tier    e2e     a suite the native `test` binary registers (ELM_TEST_PACKAGES minus stress-elm)
          stress  stress-elm, which the native `stress-test` binary runs
          out     a suite no native runner runs (the reason says so)
  kind    run | compile-error   (a `-- COMPILE-ERROR:` line, as ElmE2ETestBase.hpp hasTopLevelMain)
  reason  why a row is out ('' otherwise)
  noncore_kernels               from the last `analyse` (informational)
A test is in the target because its suite is registered, not because of the kernels it uses.

Reads the compiled corpus under $OUT/corpus/<cfg>/<suite>/<T>.{status,log,gen.mlir}, where
<T>.gen.mlir is `mlir-opt --mlir-print-op-generic` text of the compiler's bytecode.
"""
import collections
import copy
import json
import os
import re
import statistics
import sys

REPO = os.environ.get('REPO', os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..')))
BUILD = os.environ.get('BUILD', os.path.join(REPO, 'build'))
OUT = os.environ.get('OUT', os.path.join(BUILD, 'test-jvm'))
R2_TSV = os.path.join(REPO, 'test/jvm/e2e-classification.tsv')
PROFILE = os.path.join(REPO, 'test/jvm/eco-jvm-profile.json')
MANIFEST = os.path.join(REPO, 'test/jvm/manifest.tsv')
CENSUS_DIR = os.path.join(REPO, 'test/jvm/census')

# Suites the `test` binary registers (test/CMakeLists.txt ELM_TEST_PACKAGES minus stress-elm,
# which the separate `stress-test` binary runs).
def elm_test_packages():
    """ELM_TEST_PACKAGES of test/CMakeLists.txt, in order."""
    with open(os.path.join(REPO, 'test', 'CMakeLists.txt'), encoding='utf-8') as fh:
        text = fh.read()
    m = re.search(r'set\(ELM_TEST_PACKAGES\s+([^)]*)\)', text)
    if not m:
        raise SystemExit('test/CMakeLists.txt: no set(ELM_TEST_PACKAGES ...)')
    return [w for w in m.group(1).split() if not w.startswith('#')]


STRESS_SUITES = {'stress-elm'}

REGISTERED_LEGACY = {'elm', 'elm-bytes', 'eco-kernel', 'eco-system', 'elm-core', 'elm-html', 'elm-http',
              'elm-json', 'elm-parser', 'elm-random', 'elm-regex', 'elm-time', 'elm-url', 'elm-conformance',
              'elm-compile-errors', 'eco-divergence', 'eco-mlir', 'eco-elm', 'eco-elm-bytes',
              'eco-elm-core', 'eco-elm-json', 'eco-elm-regex', 'eco-elm-conformance',
              'elm-explorations', 'eco-elm-explorations'}
REGISTERED = set(elm_test_packages()) - STRESS_SUITES
assert REGISTERED == REGISTERED_LEGACY, 'ELM_TEST_PACKAGES changed: %s' % sorted(REGISTERED ^ REGISTERED_LEGACY)

CORE_KERNEL_MODULES = {'Basics', 'Bitwise', 'Char', 'Debug', 'JsArray', 'List', 'Platform', 'Process',
                       'Scheduler', 'String', 'Utils'}
HTML_STUB = 'Elm_Kernel_VirtualDom_text'

# Directives whose checks look at the program's output (CheckPatterns.hpp); a test with none of
# these but with MLIR or box checks has nothing a JVM run can verify.
OUTPUT_CHECKS = ('CHECK', 'CHECK-NOT', 'CHECK-NEXT', 'CHECK-SAME', 'CHECK-DAG', 'CHECK-LABEL')
NON_OUTPUT_CHECKS = ('CHECK-MLIR', 'CHECK-MLIR-NOT', 'BOXES', 'XFAIL-BOXES', 'TEXT-MLIR')

# eco.hashed.view/value are no longer here: the profile keeps hashIntrinsic and hashedSpine on since
# phase 5 (plans/jvm-phase5-05-compiler-switches.md, H16) and the JVM lowers them (HashOps, HashSlot).
VALUE_WORD_OPS = ['eco.tag_word', 'eco.untag', 'eco.word_tag', 'eco.is_word', 'eco.constant.spare']


# ---------------------------------------------------------------------------------------------
# candidates

def r2_rows():
    with open(R2_TSV, encoding='utf-8') as fh:
        header = fh.readline().rstrip('\n').split('\t')
        for line in fh:
            yield dict(zip(header, line.rstrip('\n').split('\t')))


def has_top_level_main(path):
    with open(path, encoding='utf-8', errors='replace') as fh:
        for line in fh:
            if line.startswith('-- COMPILE-ERROR:'):
                return True
            if len(line) >= 5 and line[:4] == 'main' and line[4] in ' \t:=\n':
                return True
    return False


def is_candidate_row(r):
    return r['class'].startswith('core-only')


def candidates():
    """R2's core-only tests (986 Html.text + 109 workers, plus the 17 R2 could only classify by
    imports), and any test added to one of their suites since R2 was written."""
    rows = list(r2_rows())
    out = []
    seen = set()
    suites = set()
    for r in rows:
        seen.add((r['suite'], r['test']))
        if is_candidate_row(r):
            suites.add(r['suite'])
            if os.path.exists(os.path.join(REPO, 'test', r['suite'], 'src', r['test'] + '.elm')):
                out.append((r['suite'], r['test']))
    for s in sorted(suites):
        src = os.path.join(REPO, 'test', s, 'src')
        for f in sorted(os.listdir(src)):
            if f.endswith('.elm') and (s, f[:-4]) not in seen and has_top_level_main(os.path.join(src, f)):
                if not directives(s, f[:-4]).get('COMPILE-ERROR'):
                    out.append((s, f[:-4]))
    return out


# ---------------------------------------------------------------------------------------------
# configs

def deep_merge(a, b):
    r = copy.deepcopy(a)
    for k, v in b.items():
        if isinstance(v, dict) and isinstance(r.get(k), dict):
            r[k] = deep_merge(r[k], v)
        else:
            r[k] = copy.deepcopy(v)
    return r


# One switch each, flipped from the compiler's default: which ops each switch adds.
DEFAULT_MINUS = {
    'taggedUnions': {'repr': {'taggedUnions': False}},
    'nullableMaybe': {'repr': {'nullableMaybe': False}},
    'nullableUser': {'repr': {'nullableUser': False}},
    'eraseWrappers': {'repr': {'eraseWrappers': False}},
    'eraseUnboxed': {'repr': {'eraseUnboxed': False}},
    'sretCtors': {'repr': {'sretCtors': False}},
    'sretResults': {'sretResults': False},
    'sretFresh': {'sretFresh': False},
    'sretTailFuncs': {'sretTailFuncs': False},
    'psplitParams': {'psplitParams': False},
    'hashIntrinsic': {'hashIntrinsic': False},
    'hashedSpine': {'hashedSpine': False},
    'listChunks': {'list': {'chunks': False}},
    'bytesFusion': {'bytesFusion': {'enabled': False}},
    'kernelGcLeaf': {'kernelGcLeaf': False},
}

# One switch each, flipped on top of the profile: what each setting the profile leaves on costs
# (and, for aggPromote, which the profile turns off, what it would add back).
PROFILE_FLIP = {
    'aggPromote': {'aggPromote': True},
    'spanIntrinsics': {'spanIntrinsics': True},
    'hashIntrinsic': {'hashIntrinsic': False},
    'arrayTemplates': {'arrayTemplates': False},
    'stringTemplates': {'stringTemplates': False},
    'valueEqTypes': {'valueEqTypes': False},
    'bytesFusion': {'bytesFusion': {'enabled': False}},
    'ctorInline': {'ctorInline': False},
    'valueEq': {'valueEq': False},
    'stringLengthOp': {'stringLengthOp': False},
    'appendSplit': {'appendSplit': False},
    'stringOrderIntrinsic': {'stringOrderIntrinsic': False},
    'consIntrinsic': {'list': {'consIntrinsic': False}},
    'callPurityAttrs': {'callPurityAttrs': False},
    'constThunks0': {'constThunks': 0},
    'cafMemo': {'cafMemo': {'enabled': False}},
    'knownCtorCase': {'repr': {'knownCtorCase': False}},
}


def write_configs(d):
    os.makedirs(d, exist_ok=True)
    with open(PROFILE, encoding='utf-8') as fh:
        profile = json.load(fh)

    def dump(name, obj):
        # Rewritten only when the text changes, and atomically: concurrent runners read these.
        text = json.dumps(obj, indent=2, sort_keys=True) + '\n'
        path = os.path.join(d, name + '.json')
        try:
            with open(path, encoding='utf-8') as fh:
                if fh.read() == text:
                    return
        except OSError:
            pass
        tmp = '%s.tmp.%d' % (path, os.getpid())
        with open(tmp, 'w', encoding='utf-8') as fh:
            fh.write(text)
        os.replace(tmp, path)

    dump('jvm', profile)
    dump('default', {})
    for k, patch in DEFAULT_MINUS.items():
        dump('v-d-' + k, patch)
    for k, patch in PROFILE_FLIP.items():
        dump('v-p-' + k, deep_merge(profile, patch))


# ---------------------------------------------------------------------------------------------
# directives

DIRECTIVE_RE = re.compile(r'^-- ([A-Z][A-Z-]*):(.*)$')


def directives(suite, test):
    """Directive name -> list of values, read as CheckPatterns.hpp does: CHECK prefixes anywhere in
    a line (in practice always column 0), every other directive at the start of a line."""
    d = collections.defaultdict(list)
    path = os.path.join(REPO, 'test', suite, 'src', test + '.elm')
    with open(path, encoding='utf-8', errors='replace') as fh:
        for line in fh:
            m = DIRECTIVE_RE.match(line.rstrip('\n'))
            if m:
                d[m.group(1)].append(m.group(2).strip())
    return d


# ---------------------------------------------------------------------------------------------
# generic-MLIR parsing

def split_top(s, sep=','):
    """Splits s at top-level occurrences of sep, respecting brackets and string literals."""
    parts, depth, cur, i, n = [], 0, [], 0, len(s)
    while i < n:
        c = s[i]
        if c == '"':
            j = i + 1
            while j < n and s[j] != '"':
                j += 2 if s[j] == '\\' else 1
            cur.append(s[i:j + 1])
            i = j + 1
            continue
        if c in '([{<':
            depth += 1
        elif c in ')]}>':
            # '->' is not a closing bracket
            if not (c == '>' and i > 0 and s[i - 1] == '-'):
                depth -= 1
        if c == sep and depth == 0:
            parts.append(''.join(cur))
            cur = []
        else:
            cur.append(c)
        i += 1
    if cur or parts:
        parts.append(''.join(cur))
    return [p.strip() for p in parts]


def match_bracket(s, i):
    """Index of the bracket closing the one at s[i]."""
    pairs = {'(': ')', '[': ']', '{': '}', '<': '>'}
    stack = [pairs[s[i]]]
    j = i + 1
    n = len(s)
    while j < n:
        c = s[j]
        if c == '"':
            j += 1
            while j < n and s[j] != '"':
                j += 2 if s[j] == '\\' else 1
        elif c in pairs:
            stack.append(pairs[c])
        elif c == stack[-1] and not (c == '>' and s[j - 1] == '-'):
            stack.pop()
            if not stack:
                return j
        j += 1
    return -1


def parse_attr_dict(body):
    """'a = 1, b, c = "x"' -> {'a': '1', 'b': None, 'c': '"x"'}"""
    out = {}
    if not body.strip():
        return out
    for part in split_top(body):
        if not part:
            continue
        m = re.match(r'^("?[A-Za-z_][\w.$]*"?)\s*(?:=\s*(.*))?$', part, re.S)
        if m:
            out[m.group(1).strip('"')] = m.group(2)
        else:
            out[part] = None
    return out


def parse_types(sig):
    """'(a, b) -> c' or '(a) -> (b, c)' -> ([a, b], [c]) ."""
    sig = sig.strip()
    if not sig.startswith('('):
        return None, None
    j = match_bracket(sig, 0)
    ins = [t for t in split_top(sig[1:j]) if t]
    rest = sig[j + 1:].strip()
    if rest.startswith('->'):
        rest = rest[2:].strip()
    if rest.startswith('('):
        k = match_bracket(rest, 0)
        outs = [t for t in split_top(rest[1:k]) if t]
    else:
        outs = [rest] if rest else []
    return ins, outs


def tail_parts(s):
    """Parses the text after an op's operand list (or after a region close):
    [<{props}>] [({ ...] [{attrs}] [: sig]. Returns (props, attrs, sig, opens_region)."""
    props, attrs, sig = {}, {}, None
    s = s.strip()
    if s.startswith('<{'):
        j = match_bracket(s, 0)
        props = parse_attr_dict(s[2:j - 1])
        s = s[j + 1:].strip()
    if s.startswith('['):  # successors (none expected)
        j = match_bracket(s, 0)
        s = s[j + 1:].strip()
    if s == '({' or s.endswith('({'):
        return props, attrs, None, True
    if s.startswith('{'):
        j = match_bracket(s, 0)
        attrs = parse_attr_dict(s[1:j])
        s = s[j + 1:].strip()
    if s.startswith(':'):
        sig = s[1:].strip()
    return props, attrs, sig, False


OP_START = re.compile(r'^\s*(?:(%[\w#:]+(?:\s*,\s*%[\w#:]+)*)\s*=\s*)?"([\w.$]+)"\((.*)$')


def mlir_string_utf16_len(lit):
    """Length in UTF-16 units of an MLIR string literal body (escapes: \\xx hex, \\\\, \\", \\n, \\t)."""
    out = bytearray()
    i, n = 0, len(lit)
    while i < n:
        c = lit[i]
        if c == '\\' and i + 1 < n:
            nx = lit[i + 1]
            if nx in '\\"':
                out += nx.encode()
                i += 2
            elif nx == 'n':
                out += b'\n'
                i += 2
            elif nx == 't':
                out += b'\t'
                i += 2
            else:
                out.append(int(lit[i + 1:i + 3], 16))
                i += 3
        else:
            out += c.encode('utf-8')
            i += 1
    s = out.decode('utf-8', errors='replace')
    return sum(2 if ord(ch) > 0xFFFF else 1 for ch in s)


class Op:
    __slots__ = ('name', 'props', 'attrs', 'ins', 'outs', 'nres', 'depth', 'func', 'line', 'regions')

    def __init__(self, name, depth, func, line):
        self.name, self.depth, self.func, self.line = name, depth, func, line
        self.props, self.attrs, self.ins, self.outs, self.nres, self.regions = {}, {}, None, None, 0, 0


def parse_module(path):
    """Returns (ops, funcs). ops: every op in order. funcs: list of dicts
    {name, sym_visibility, type, attrs, nops, maxdepth, op_index_range}."""
    ops, funcs = [], []
    stack = []  # open region ops
    cur_func = None
    with open(path, encoding='utf-8', errors='replace') as fh:
        lines = fh.readlines()
    for ln, raw in enumerate(lines, 1):
        line = raw.rstrip('\n')
        s = line.strip()
        if not s or s.startswith('^') or s.startswith('//'):
            continue
        if s.startswith('}, {'):
            if stack:
                stack[-1].regions += 1
            continue
        if s.startswith('})'):
            op = stack.pop()
            props, attrs, sig, _ = tail_parts(s[2:])
            op.props.update(props)
            op.attrs.update(attrs)
            if sig:
                op.ins, op.outs = parse_types(sig)
            if op.name == 'func.func' and cur_func is not None and cur_func['op'] is op:
                cur_func['attrs'] = dict(op.attrs)
                cur_func['props'] = dict(op.props)
                funcs.append(cur_func)
                cur_func = None
            continue
        m = OP_START.match(s)
        if not m:
            continue
        results, name, rest = m.group(1), m.group(2), m.group(3)
        depth = sum(1 for o in stack if o.name != 'builtin.module' and o.name != 'func.func')
        op = Op(name, depth, cur_func['name'] if cur_func else None, ln)
        if results:
            nres = 0
            for r in split_top(results):
                mm = re.match(r'%[\w#]+:(\d+)$', r)
                nres += int(mm.group(1)) if mm else 1
            op.nres = nres
        j = match_bracket('(' + rest, 0)
        after = ('(' + rest)[j + 1:]
        props, attrs, sig, opens = tail_parts(after)
        op.props, op.attrs = props, attrs
        if sig:
            op.ins, op.outs = parse_types(sig)
        ops.append(op)
        if name == 'func.func':
            sym = (props.get('sym_name') or '').strip('"')
            cur_func = {'name': sym, 'op': op, 'type': props.get('function_type'),
                        'vis': (props.get('sym_visibility') or '').strip('"'),
                        'first': len(ops), 'nops': 0, 'maxdepth': 0}
        elif cur_func is not None:
            cur_func['nops'] += 1
            cur_func['maxdepth'] = max(cur_func['maxdepth'], depth + (1 if opens else 0))
        if opens:
            op.regions = 1
            stack.append(op)
    for f in funcs:
        f['props'] = f['op'].props
        f['attrs'] = f['op'].attrs
    return ops, funcs


def kernel_module(sym):
    m = re.match(r'(Elm|Eco)_Kernel_([A-Za-z0-9]+)_', sym)
    if m:
        return m.group(1), m.group(2)
    return None, None


def is_core_kernel(sym):
    pfx, mod = kernel_module(sym)
    return pfx == 'Elm' and mod in CORE_KERNEL_MODULES


# ---------------------------------------------------------------------------------------------
# per-program facts

def program_facts(path):
    ops, funcs = parse_module(path)
    kernels = {}
    for f in funcs:
        if 'is_kernel' in f['attrs']:
            kernels[f['name']] = (f['type'], tuple(sorted(f['attrs'])))
    calls = collections.Counter()
    for o in ops:
        if o.name in ('eco.call', 'eco.papCreate', 'eco.papExtend'):
            for k in ('callee', 'function'):
                v = o.props.get(k) or o.attrs.get(k)
                if v:
                    calls[v.lstrip('@')] += 1
    worker = 'Elm_Kernel_Platform_worker' in kernels
    return {'ops': ops, 'funcs': funcs, 'kernels': kernels, 'calls': calls, 'worker': worker}


# ---------------------------------------------------------------------------------------------
# analyse

def status_of(cfg, suite, test):
    p = os.path.join(OUT, 'corpus', cfg, suite, test + '.status')
    if not os.path.exists(p):
        return 'not-compiled'
    with open(p) as fh:
        return fh.read().strip()


def first_error(cfg, suite, test, ext):
    p = os.path.join(OUT, 'corpus', cfg, suite, test + ext)
    if not os.path.exists(p):
        return ''
    with open(p, encoding='utf-8', errors='replace') as fh:
        txt = fh.read()
    # Compiler errors: the "-- TITLE ----" line and the next non-blank line.
    lines = [l.strip() for l in txt.splitlines() if l.strip()]
    for i, l in enumerate(lines):
        if l.startswith('-- ') and l.endswith('-'):
            nxt = lines[i + 1] if i + 1 < len(lines) else ''
            return (l.strip('- ') + ': ' + nxt)[:200]
        if 'error:' in l:
            return l[:200]
        if 'Error:' in l:
            msg = l[l.index('Error:'):]
            if msg.endswith('details for the developers:') and i + 1 < len(lines):
                msg += ' ' + lines[i + 1]
            return ('compiler crash: ' + msg)[:200]
    return (lines[-1] if lines else 'no output')[:200]


def classify(suite, test, facts, directive_map):
    """-> (gate, reason)."""
    noncore = sorted(k for k in facts['kernels'] if not is_core_kernel(k) and k != HTML_STUB)
    out_checks = [k for k in OUTPUT_CHECKS if directive_map.get(k)]
    other_checks = [k for k in NON_OUTPUT_CHECKS if directive_map.get(k)]
    reasons = []
    if directive_map.get('JS-ONLY'):
        reasons.append('JS-ONLY test (native harnesses skip it)')
    if not out_checks and other_checks:
        reasons.append('only non-output checks (%s): nothing a JVM run can verify' % ','.join(other_checks))
    if facts['worker']:
        if noncore:
            reasons.insert(0, 'worker; non-core kernels: ' + ' '.join(noncore))
        ports = sorted(k for k in facts['kernels'] if k.startswith('Elm_Kernel_Platform_register') and k.endswith('Port'))
        if ports:
            reasons.append('worker with ports (G2 excludes ports): ' + ' '.join(ports))
        gate = 'G2'
    else:
        if noncore:
            reasons.insert(0, 'non-core kernels: ' + ' '.join(noncore))
        if HTML_STUB not in facts['kernels']:
            reasons.append('main is not Html.text (no %s)' % HTML_STUB)
        gate = 'G1'
    if suite not in REGISTERED:
        reasons.append('suite %s is not registered in the `test` binary' % suite)
    if reasons:
        return 'out', '; '.join(reasons), noncore
    return gate, '', noncore


def analyse():
    os.makedirs(CENSUS_DIR, exist_ok=True)
    cands = candidates()
    cand_set = set(cands)
    manifest = []
    programs = {}  # (suite,test) -> facts, for tests compiled under jvm
    for suite, test in cands:
        st = status_of('jvm', suite, test)
        dm = directives(suite, test)
        if st != 'ok':
            ext = '.log' if st == 'compile-fail' else '.ecoc.mlir'
            manifest.append((suite, test, 'out', '%s under the JVM profile: %s' % (st, first_error('jvm', suite, test, ext)), ''))
            continue
        facts = program_facts(os.path.join(OUT, 'corpus', 'jvm', suite, test + '.gen.mlir'))
        programs[(suite, test)] = facts
        gate, reason, noncore = classify(suite, test, facts, dm)
        manifest.append((suite, test, gate, reason, ' '.join(noncore)))
    # Every other R2 test: out, with R2's class as the reason.
    for r in r2_rows():
        key = (r['suite'], r['test'])
        if key in cand_set:
            continue
        if r['class'] == 'compile-error':
            reason = 'COMPILE-ERROR test (nothing runs)'
        else:
            reason = 'not compiled: R2 class "%s" uses packages beyond elm/core' % r['class']
        if r['suite'] not in REGISTERED:
            reason += '; suite %s is not registered in the `test` binary' % r['suite']
        manifest.append((r['suite'], r['test'], 'out', reason, ''))
    manifest.sort()
    write_manifest_v2({(m[0], m[1]): (m[2] if m[2] in ('G1', 'G2') else '', m[4]) for m in manifest})

    g1 = [k for k, g, in ((m[:2], m[2]) for m in manifest) if g == 'G1']
    g2 = [k for k, g, in ((m[:2], m[2]) for m in manifest) if g == 'G2']
    write_census('G1', [(k, programs[k]) for k in g1])
    write_census('G2', [(k, programs[k]) for k in g2])
    # Workers that are out only for their Json (flags decoder / port codec) kernels.
    workers = [(k, programs[k]) for k in programs if programs[k]['worker']]
    write_census('workers-all', workers)
    summary(manifest, programs)
    compare_configs()


def current_dialect_ops():
    """eco op names the dialect sources in runtime/src/codegen/*.td define today."""
    names = set()
    d = os.path.join(REPO, 'runtime/src/codegen')
    for f in os.listdir(d):
        if f.endswith('.td'):
            with open(os.path.join(d, f), encoding='utf-8') as fh:
                names |= {'eco.' + n for n in re.findall(r'Eco_[A-Za-z]*Op<"([A-Za-z0-9_.]+)"', fh.read())}
    return names


def write_census(label, progs):
    d = CENSUS_DIR
    op_occ = collections.Counter()
    op_files = collections.Counter()
    op_attrs = collections.defaultdict(collections.Counter)
    op_shapes = collections.defaultdict(collections.Counter)
    func_attrs = collections.Counter()
    func_attr_files = collections.Counter()
    kern_sigs = collections.defaultdict(collections.Counter)
    kern_tests = collections.Counter()
    kern_attrs = collections.defaultdict(collections.Counter)
    multi_result_funcs = []
    funcs_per_prog = []
    biggest = []
    deepest = []
    long_strings = []
    max_string = (0, None)
    nres_multi = collections.Counter()
    caf_sigs = collections.Counter()
    main_sigs = collections.Counter()
    main_bodies = collections.Counter()
    globals_n = 0
    globals_unmatched = []
    tt_keys = collections.Counter()
    func_vis = collections.Counter()
    for (suite, test), f in progs:
        tname = suite + '/' + test
        seen_ops = set()
        fnames = {x['name']: x for x in f['funcs']}
        for x in f['funcs']:
            func_vis[x['vis'] or 'public'] += 1
            if 'eco.caf_memo' in x['attrs']:
                caf_sigs[x['type']] += 1
            if x['name'] == 'main':
                main_sigs[x['type']] += 1
                body = [o.name + ('(' + (o.attrs.get('callee') or '').lstrip('@').split('_$_')[0].split('_')[-1] + ')' if o.name == 'eco.call' else '')
                        for o in f['ops'][x['first']:x['first'] + x['nops']]]
                main_bodies[' ; '.join(body)] += 1
        for o in f['ops']:
            if o.name == 'eco.global':
                globals_n += 1
                sym = (o.attrs.get('sym_name') or o.props.get('sym_name') or '').strip('"')
                # A pointer CAF's slot is __eco_caf$<thunk>, a scalar (i64/f64/i32) CAF's __eco_cafs$<thunk>.
                target = sym.replace('__eco_cafs$', '', 1) if sym.startswith('__eco_cafs$') else sym.replace('__eco_caf$', '', 1)
                if target not in fnames or 'eco.caf_memo' not in fnames[target]['attrs']:
                    globals_unmatched.append((tname, sym))
            if o.name == 'eco.type_table':
                tt_keys[' '.join(sorted(list(o.attrs) + list(o.props)))] += 1
        for o in f['ops']:
            if o.name in ('builtin.module',):
                continue
            op_occ[o.name] += 1
            seen_ops.add(o.name)
            for a in list(o.props) + list(o.attrs):
                op_attrs[o.name][a] += 1
            if o.name != 'func.func':
                shape = '(%s) -> (%s)' % (', '.join(o.ins or []), ', '.join(o.outs or []))
                op_shapes[o.name][shape] += 1
            if o.nres > 1:
                nres_multi[o.name] += 1
            if o.name == 'eco.string_literal':
                v = o.props.get('value') or o.attrs.get('value') or '""'
                n16 = mlir_string_utf16_len(v.strip()[1:-1])
                if n16 > max_string[0]:
                    max_string = (n16, tname)
                if n16 > 20000:
                    long_strings.append((tname, n16))
        for o in seen_ops:
            op_files[o] += 1
        user_funcs = [x for x in f['funcs'] if 'is_kernel' not in x['attrs']]
        funcs_per_prog.append(len(user_funcs))
        for x in f['funcs']:
            for a in x['attrs']:
                func_attrs[a] += 1
            ins, outs = parse_types(x['type'] or '() -> ()')
            if outs and len(outs) > 1:
                multi_result_funcs.append((tname, x['name'], x['type']))
            if 'is_kernel' not in x['attrs']:
                biggest.append((x['nops'], tname, x['name']))
                deepest.append((x['maxdepth'], tname, x['name']))
        for a in {a for x in f['funcs'] for a in x['attrs']}:
            func_attr_files[a] += 1
        for k, (ty, attrs) in f['kernels'].items():
            kern_sigs[k][ty] += 1
            kern_tests[k] += 1
            for a in attrs:
                kern_attrs[k][a] += 1

    def w(name, header, rows):
        with open(os.path.join(d, '%s-%s.tsv' % (label, name)), 'w', encoding='utf-8') as fh:
            fh.write('\t'.join(header) + '\n')
            for r in rows:
                fh.write('\t'.join(str(x) for x in r) + '\n')

    cur = current_dialect_ops()

    def in_cur(op):
        return ('yes' if op in cur else 'NO') if op.startswith('eco.') else '-'

    w('ops', ['op', 'occurrences', 'programs', 'attributes(name=count)', 'multi_result_count', 'in_current_dialect'],
      [(op, op_occ[op], op_files[op],
        ' '.join('%s=%d' % kv for kv in sorted(op_attrs[op].items())), nres_multi.get(op, 0), in_cur(op))
       for op in sorted(op_occ)])
    w('op-shapes', ['op', 'shape', 'occurrences'],
      [(op, sh, n) for op in sorted(op_shapes) for sh, n in sorted(op_shapes[op].items(), key=lambda kv: -kv[1])])
    w('func-attrs', ['attribute', 'functions', 'programs'],
      [(a, func_attrs[a], func_attr_files[a]) for a in sorted(func_attrs)])
    w('kernels', ['symbol', 'programs', 'signatures', 'n_signatures', 'decl_attributes'],
      [(k, kern_tests[k], ' | '.join('%s (%d)' % kv for kv in sorted(kern_sigs[k].items())), len(kern_sigs[k]),
        ' '.join(sorted(kern_attrs[k]))) for k in sorted(kern_sigs)])
    biggest.sort(reverse=True)
    deepest.sort(reverse=True)
    stats = {
        'programs': len(progs),
        'funcs_per_program_max': max(funcs_per_prog) if funcs_per_prog else 0,
        'funcs_per_program_median': statistics.median(funcs_per_prog) if funcs_per_prog else 0,
        'largest_functions': biggest[:10],
        'deepest_functions': deepest[:10],
        'multi_result_funcs': multi_result_funcs[:50],
        'multi_result_func_count': len(multi_result_funcs),
        'multi_result_ops': dict(nres_multi),
        'max_string_literal_utf16': max_string,
        'string_literals_over_20000': long_strings,
        'distinct_ops': len(op_occ),
        'kernel_symbols': len(kern_sigs),
        'kernels_with_multiple_signatures': [k for k in kern_sigs if len(kern_sigs[k]) > 1],
        'value_word_ops_present': {o: op_occ[o] for o in VALUE_WORD_OPS if op_occ.get(o)},
        'caf_memo_signatures': dict(caf_sigs),
        'main_signatures': dict(main_sigs),
        'main_bodies': dict(main_bodies.most_common(10)),
        'eco_global_count': globals_n,
        'eco_global_without_caf_memo_func': globals_unmatched[:20],
        'type_table_attribute_sets': dict(tt_keys),
        'func_visibility': dict(func_vis),
        'ops_not_in_current_dialect': {o: op_occ[o] for o in op_occ if o.startswith('eco.') and o not in cur},
    }
    with open(os.path.join(d, '%s-stats.json' % label), 'w', encoding='utf-8') as fh:
        json.dump(stats, fh, indent=1, default=str)
        fh.write('\n')


def summary(manifest, programs):
    by = collections.defaultdict(collections.Counter)
    for suite, test, gate, reason, _ in manifest:
        by[suite][gate] += 1
    reasons = collections.Counter()
    for suite, test, gate, reason, _ in manifest:
        if gate == 'out':
            key = re.sub(r'non-core kernels: .*?(;|$)', 'non-core kernels\\1', reason)
            key = re.sub(r'R2 class "[^"]*"', 'R2 class', key)
            key = re.sub(r'\(G2 excludes ports\): .*?(;|$)', '(G2 excludes ports)\\1', key)
            key = re.sub(r'(compile-fail|verify-fail) under the JVM profile: .*', '\\1 under the JVM profile', key)
            reasons[key] += 1
    with open(os.path.join(CENSUS_DIR, 'manifest-summary.tsv'), 'w', encoding='utf-8') as fh:
        fh.write('suite\tG1\tG2\tout\ttotal\n')
        tot = collections.Counter()
        for s in sorted(by):
            c = by[s]
            tot.update(c)
            fh.write('%s\t%d\t%d\t%d\t%d\n' % (s, c['G1'], c['G2'], c['out'], sum(c.values())))
        fh.write('TOTAL\t%d\t%d\t%d\t%d\n' % (tot['G1'], tot['G2'], tot['out'], sum(tot.values())))
    with open(os.path.join(CENSUS_DIR, 'manifest-out-reasons.tsv'), 'w', encoding='utf-8') as fh:
        fh.write('reason\tcount\n')
        for k, n in reasons.most_common():
            fh.write('%s\t%d\n' % (k, n))


# ---------------------------------------------------------------------------------------------
# config comparison (default, profile, one-switch variants) over the sample

def op_counts(cfg, suite, test):
    p = os.path.join(OUT, 'corpus', cfg, suite, test + '.gen.mlir')
    if status_of(cfg, suite, test) != 'ok' or not os.path.exists(p):
        return None
    f = program_facts(p)
    c = collections.Counter(o.name for o in f['ops'])
    # pseudo-ops for shapes that are not op names
    c['<func with >1 result>'] = sum(1 for x in f['funcs'] if len(parse_types(x['type'] or '() -> ()')[1] or []) > 1)
    c['<!eco.tuple/record/custom/cons aggregate type>'] = sum(
        1 for o in f['ops'] for t in (o.ins or []) + (o.outs or []) if re.match(r'!eco\.(tuple|record|custom|cons)', t))
    c['<func attr eco.list_chunks>'] = sum(1 for x in f['funcs'] if 'eco.list_chunks' in x['attrs'])
    c['<func attr eco.gc_leaf>'] = sum(1 for x in f['funcs'] if 'eco.gc_leaf' in x['attrs'])
    c['<eco.call attr eco.cse_safe>'] = sum(1 for o in f['ops'] if 'eco.cse_safe' in o.attrs)
    c['<kernel decls>'] = len(f['kernels'])
    return c


def sample():
    """30 tests from the candidates whose default-config and profile MLIR cover the most of the ops the
    profile is meant to remove or that a profile setting left on produces, then the most distinct
    ops; greedy, deterministic."""
    cands = [c for c in candidates() if status_of('default', *c) == 'ok' and status_of('jvm', *c) == 'ok']
    sets = {}
    for c in cands:
        oc = op_counts('default', *c)
        oc2 = op_counts('jvm', *c)
        sets[c] = {k for k, v in oc.items() if v} | {'jvm:' + k for k, v in oc2.items() if v}
    target = set(VALUE_WORD_OPS) | {'<func with >1 result>', '<func attr eco.list_chunks>', 'jvm:eco.hash',
                                    'jvm:eco.hashed.view', 'jvm:eco.array.foldl', 'jvm:eco.array.map',
                                    'eco.list.map',
                                    'eco.make.custom', 'eco.make.tuple2', 'eco.make.tuple3',
                                    'jvm:eco.make.custom', 'jvm:eco.make.tuple2', 'jvm:eco.make.tuple3',
                                    'jvm:<!eco.tuple/record/custom/cons aggregate type>', 'jvm:eco.global',
                                    'jvm:eco.papCreateGroup', 'jvm:eco.string.length', 'jvm:eco.value.eq'}
    chosen, covered = [], set()
    for _ in range(30):
        best = max((c for c in cands if c not in chosen),
                   key=lambda c: (len((sets[c] - covered) & target), len(sets[c] - covered), len(sets[c]), c))
        chosen.append(best)
        covered |= sets[best]
    return chosen


def compare_configs():
    samp_path = os.path.join(OUT, 'sample.tsv')
    full = [c for c in candidates() if status_of('default', *c) == 'ok' and status_of('jvm', *c) == 'ok']
    # Whole-candidate default vs profile.
    tot_def, tot_jvm = collections.Counter(), collections.Counter()
    files_def, files_jvm = collections.Counter(), collections.Counter()
    for c in full:
        a, b = op_counts('default', *c), op_counts('jvm', *c)
        tot_def.update(a)
        tot_jvm.update(b)
        files_def.update({k for k, v in a.items() if v})
        files_jvm.update({k for k, v in b.items() if v})
    with open(os.path.join(CENSUS_DIR, 'default-vs-profile.tsv'), 'w', encoding='utf-8') as fh:
        fh.write('op\tdefault_occurrences\tdefault_programs\tprofile_occurrences\tprofile_programs\n')
        for k in sorted(set(tot_def) | set(tot_jvm)):
            if tot_def[k] or tot_jvm[k]:
                fh.write('%s\t%d\t%d\t%d\t%d\n' % (k, tot_def[k], files_def[k], tot_jvm[k], files_jvm[k]))
    if not os.path.exists(samp_path):
        return
    samp = [tuple(l.rstrip('\n').split('\t')) for l in open(samp_path) if l.strip()]
    cfgs = ['default', 'jvm'] + sorted(n[:-5] for n in os.listdir(os.path.join(OUT, 'configs')) if n.startswith('v-'))
    totals = {}
    fails = {}
    for cfg in cfgs:
        t = collections.Counter()
        nf = 0
        for c in samp:
            oc = op_counts(cfg, *c)
            if oc is None:
                nf += 1
                continue
            t.update(oc)
        totals[cfg] = t
        fails[cfg] = nf
    keys = sorted({k for t in totals.values() for k in t})
    with open(os.path.join(CENSUS_DIR, 'sample-variants.tsv'), 'w', encoding='utf-8') as fh:
        fh.write('op\t' + '\t'.join(cfgs) + '\n')
        fh.write('<failed compiles>\t' + '\t'.join(str(fails[c]) for c in cfgs) + '\n')
        for k in keys:
            fh.write(k + '\t' + '\t'.join(str(totals[c][k]) for c in cfgs) + '\n')
    # Per variant: the ops whose count changes against its base (default for v-d-*, jvm for v-p-*).
    with open(os.path.join(CENSUS_DIR, 'sample-variant-deltas.tsv'), 'w', encoding='utf-8') as fh:
        fh.write('variant\tbase\top\tbase_count\tvariant_count\n')
        for cfg in cfgs:
            if not cfg.startswith('v-'):
                continue
            base = 'default' if cfg.startswith('v-d-') else 'jvm'
            for k in keys:
                if totals[base][k] != totals[cfg][k]:
                    fh.write('%s\t%s\t%s\t%d\t%d\n' % (cfg, base, k, totals[base][k], totals[cfg][k]))
        for k in keys:
            if totals['default'][k] != totals['jvm'][k]:
                fh.write('jvm\tdefault\t%s\t%d\t%d\n' % (k, totals['default'][k], totals['jvm'][k]))


# ---------------------------------------------------------------------------------------------
# manifest v2

def native_has_top_level_main(path):
    """ElmE2ETestBase.hpp hasTopLevelMain, byte for byte: std::getline lines (no '\\n', a '\\r'
    kept), a line starting `-- COMPILE-ERROR:`, or `main` followed by ' ', '\\t', ':' or '='."""
    with open(path, 'rb') as fh:
        data = fh.read()
    for line in data.split(b'\n'):
        if line.startswith(b'-- COMPILE-ERROR:'):
            return True
        if len(line) >= 5 and line[:4] == b'main' and line[4:5] in (b' ', b'\t', b':', b'='):
            return True
    return False


def is_compile_error(path):
    with open(path, 'rb') as fh:
        return any(l.startswith(b'-- COMPILE-ERROR:') for l in fh.read().split(b'\n'))


def discover(suite):
    """ElmE2ETestBase.hpp discoverTests: regular src/*.elm files (not recursive) with a top-level
    main or a COMPILE-ERROR line, sorted."""
    src = os.path.join(REPO, 'test', suite, 'src')
    out = []
    for f in sorted(os.listdir(src)):
        p = os.path.join(src, f)
        if f.endswith('.elm') and os.path.isfile(p) and not os.path.islink(p) and native_has_top_level_main(p):
            out.append(f[:-4])
    return out


def test_suites():
    """Every test/<dir> with an elm.json and a src/ directory: (suite, tier, out reason)."""
    pkgs = elm_test_packages()
    rows = []
    for d in sorted(os.listdir(os.path.join(REPO, 'test'))):
        base = os.path.join(REPO, 'test', d)
        if not (os.path.isfile(os.path.join(base, 'elm.json')) and os.path.isdir(os.path.join(base, 'src'))):
            continue
        if d in STRESS_SUITES and d in pkgs:
            rows.append((d, 'stress', ''))
        elif d in pkgs:
            rows.append((d, 'e2e', ''))
        elif d == 'conformance':
            rows.append((d, 'out', 'conformance scripts (autobahn.sh/h2spec.sh): local only, no output checks'))
        else:
            rows.append((d, 'out', 'suite %s is registered in no native runner (not in ELM_TEST_PACKAGES)' % d))
    return rows


def current_gates():
    """(suite, test) -> (gate, noncore_kernels) from the current manifest (v1 or v2)."""
    gates = {}
    if not os.path.exists(MANIFEST):
        return gates
    with open(MANIFEST, encoding='utf-8') as fh:
        header = fh.readline().rstrip('\n').split('\t')
        for line in fh:
            r = dict(zip(header, line.rstrip('\n').split('\t')))
            g = r.get('gate', '')
            gates[(r['suite'], r['test'])] = (g if g in ('G1', 'G2') else '', r.get('noncore_kernels', ''))
    return gates


def write_manifest_v2(gates):
    rows = []
    for suite, tier, reason in test_suites():
        for t in discover(suite):
            kind = 'compile-error' if is_compile_error(os.path.join(REPO, 'test', suite, 'src', t + '.elm')) else 'run'
            gate, noncore = gates.get((suite, t), ('', ''))
            if tier != 'e2e':
                gate = ''
            rows.append((suite, t, gate, tier, kind, reason, noncore))
    rows.sort()
    tmp = MANIFEST + '.tmp.%d' % os.getpid()
    with open(tmp, 'w', encoding='utf-8') as fh:
        fh.write('suite\ttest\tgate\ttier\tkind\treason\tnoncore_kernels\n')
        for row in rows:
            fh.write('\t'.join(row) + '\n')
    os.replace(tmp, MANIFEST)
    by = collections.Counter((r[3], r[4]) for r in rows)
    print('manifest: %d rows (%s) -> %s' % (len(rows), ', '.join('%s/%s %d' % (k[0], k[1], n) for k, n in sorted(by.items())), MANIFEST))


def check_manifest():
    """Every program the suites discover has a row (a row of tier `out` is the skip list: it gives
    the reason), and every row a program."""
    listed = set(current_gates())
    found = {(suite, t) for suite, _, _ in test_suites() for t in discover(suite)}
    for what, keys in (('is in no row of', found - listed), ('is no test program but has a row in', listed - found)):
        for suite, t in sorted(keys):
            print('jvm manifest: FAIL: %s/%s %s test/jvm/manifest.tsv' % (suite, t, what))
    if found != listed:
        print('jvm manifest: run `python3 test/jvm/jvm_corpus.py manifest`')
        return 1
    print('jvm manifest: %d test programs, each with a row' % len(found))
    return 0


def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else ''
    if cmd == 'check-manifest':
        sys.exit(check_manifest())
    if cmd == 'manifest':
        write_manifest_v2(current_gates())
        return
    if cmd == 'suites':
        for s in elm_test_packages():
            print(s)
        return
    if cmd == 'candidates':
        for s, t in candidates():
            print('%s\t%s' % (s, t))
    elif cmd == 'configs':
        write_configs(sys.argv[2])
    elif cmd == 'sample':
        for s, t in sample():
            print('%s\t%s' % (s, t))
    elif cmd == 'analyse':
        analyse()
    else:
        print(__doc__)
        sys.exit(2)


if __name__ == '__main__':
    main()
