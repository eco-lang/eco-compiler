#!/usr/bin/env python3
"""jvm-box-census-static.py: the static box census of generated JVM code (plans/jvm-phase4-01-box-census.md;
from the phase-4 boxing research; design_docs/jvm-backend/values-and-shapes.md §8).

Counts every primitive box and unbox in the SSA-form `jvm` dialect (`eco-jvmc X.mlir --emit=jvm-mlir`) of
  - the corpus: every program of <build>/test-jvm/corpus/jvm/<suite>/<Test>.mlir whose .status is `ok`
    (its <Test>.ecoc.mlir, when present, splits closure applications by the papExtend's _call_kind);
  - M1: the compiler under the JVM profile, <build>/compiler/build-jvm/bin/eco-compiler-jvm.mlir, when present
    (nothing is built: a missing M1 is reported and skipped);
classifies each by cause, prints a summary, writes TSVs, and checks the counts against an allow-list.

Usage: jvm-box-census-static.py [--corpus DIR] [--m1 FILE|none] [--m1-eco FILE] [--suite S[,S]] [--jvmc PATH]
                                [--kernel-twins JAR|TSV|none]
                                [--jobs N] [--cache DIR] [--out PREFIX] [--allowlist FILE[#section]|none]
  --out PREFIX     PREFIX.tsv (label direction code cause kind count), PREFIX.patterns.tsv (the source
                   functions behind each cause), PREFIX.summary.txt; default <build>/test-jvm/box-census-static
  --kernel-twins   the kernel twin table the lowering uses (design_docs/jvm-backend/closures-and-calls.md §14): a
                   runtime jar holding META-INF/eco/kernel-twins.tsv, a .tsv, or none; default
                   <build>/jvm/eco-runtime.jar (its table, or none). Its sha256 is part of the cache stamp
  --cache DIR      lowered .jvm.mlir files, reused while newer than their input and lowered by the same
                   eco-jvmc; default <build>/test-jvm/box-census-static.cache
  --allowlist      default <repo>/test/jvm/box-allowlist.md#static: glob patterns over
                   "<direction> <code> <cause>" (e.g. "box W1 *"), one per line, # comments; in a .md file only
                   the lines of fenced blocks with the info string `box-allowlist <section>`
Exit status: 0 when every non-zero count is allow-listed, 1 otherwise (each one is listed), 2 on an error.

Counted ops (generated code only; the runtime and kernel jars are not scanned, see
test/scripts/check-jvm-kernel-boxing.sh and the run-time census for them):
  box:   Rt.boxInt / boxFloat / boxChar, Long.valueOf, Double.valueOf, ElmChar.of
  unbox: Rt.unboxInt / unboxFloat / unboxChar, Long.longValue, Double.doubleValue, ElmChar.code
Bool (Rt.boxBool/unboxBool) is not a box: True/False are the two canonical Boolean constants.

Classification rules (first rule that matches wins):
  BOX (by where the boxed value goes; follows aastore into an Object[] to that array's consumer)
   S1 shape-get          op inside a generated shape class (eco/program/shapes/*): the generic get(i)
   E1 entry-result       inside a closure class (eco/program/fn/**), value returned (a boxed entry, heldValue)
   W3 wide-apply         an element of the Object[] given to Closure.apply (more than four arguments, the
                         array convention; Fn's default above four)
   A1 apply-arg[kind]    operand of a closure entry: call1..4 / call_<sig> / sat, or
                         eco/program/Fn.call_<sig> / boxed_<sig> (kind = eco papExtend _call_kind,
                         `indirect` for an indirect eco.call, `?` when unmatched); every box inside
                         eco/program/Fn is A1 apply-arg[Fn]
   P1 pap-capture        stored into the Object[] given to a closure class's constructor (wide captures)
   K1 kernel-arg[K.m]    operand of an invoke on eco/kernel/** (always an eco.box in the eco MLIR)
   L1 listops-arg[m]     operand of eco/runtime/ListOps.* (closure-path list templates: fold acc ...)
   D1 dbg                operand of Rt.dbg*/dbgUntyped/debugToString*
   C1 direct-call-arg    operand of an invokestatic on eco/program/P* (callee parameter !eco.value)
   R1 return             jvm.return in an ordinary method (result !eco.value)
   J1 join               block argument (goto/if operands)
   H1 hash               eco/kernel/eco/ValueHash.hash (boxed hash of a value)
   G1 global             putstatic (eco.store_global / CAF slot)
   F1 heap-slot          putfield / invokespecial_init of a shape or other class (a boxed slot)
   W1 wide-generic       operand of Rt.record/Rt.custom(Object[]): a layout wider than 125 slots
   O1 runtime-arg[m]     operand of another eco/runtime/* method
   X1 other
  UNBOX (by where the boxed value comes from; looks through checkcast)
   S2 shape-create       inside a generated shape class: the create(Object[]) factory
   E2 entry-arg          a parameter (or sat's Object[] element) of a closure class's method
   A2 apply-result[kind] result of a closure entry (Closure.apply / call1..4 / Fn.boxed_<sig>), unboxed
                         by Closure.resultJ/D/C or Rt.unbox*
   T2 template-capture   Closure.heldValue (eco.project.closure on a generic partial application) or
                         a wide closure's `cs` element
   K2 kernel-result[K.m] result of an eco/kernel/** invoke
   L2 listops-result[m]  result of eco/runtime/ListOps.* / ListBuilder.get*
   C2 direct-call-result result of an invokestatic on eco/program/P*
   M2 param              method parameter of an ordinary method (parameter !eco.value)
   J2 join               block argument
   F2 heap-field         getfield / shape accessor result (a boxed slot holding a primitive)
   W2 wide-args          aaload from an Object[] parameter of an ordinary method (JVM_CGEN_004: more
                         than 255 parameter slots) or from a wide generic object's array
   O2 runtime-result[m]  result of another eco/runtime/* method
   X2 other
The closure rules name phase 4's closure ABI (design_docs/jvm-backend/closures-and-calls.md). Closure.resultJ/D/C
count as unboxes (the boxed result of a boxed entry, taken raw).
"""
import re
import sys
import collections

BOX_RE = re.compile(r'@"(eco/runtime/Rt)"::@(boxInt|boxFloat|boxChar)\(|@"(java/lang/Long)"::@(valueOf)\(|'
                    r'@"(java/lang/Double)"::@(valueOf)\(|@"(eco/runtime/ElmChar)"::@(of)\(')
UNBOX_RE = re.compile(r'@"(eco/runtime/Rt)"::@(unboxInt|unboxFloat|unboxChar)\(|@"(java/lang/Long)"::@(longValue)\(|'
                      r'@"(java/lang/Double)"::@(doubleValue)\(|@"(eco/runtime/ElmChar)"::@(code)\(|'
                      r'@"(eco/runtime/Closure)"::@(resultJ|resultD|resultC)\(')
DEF_RE = re.compile(r'^\s*(%[\w.$#-]+)\s*=\s*(jvm\.[a-z_0-9]+)(.*)$')
INVOKE_RE = re.compile(r'@"([^"]+)"::@("[^"]+"|[\w$<>~.-]+)')
VAL_RE = re.compile(r'%[\w.$#-]+')
BLOCK_RE = re.compile(r'^\s*\^(bb\d+)(\((.*)\))?:')
CLASS_RE = re.compile(r'^\s*jvm\.class @"([^"]+)"')
METHOD_RE = re.compile(r'^\s*jvm\.method @("[^"]+"|[\w$~.<>-]+) "([^"]*)"')

KIND_OF = {'boxInt': 'Int', 'boxFloat': 'Float', 'boxChar': 'Char', 'unboxInt': 'Int', 'unboxFloat': 'Float',
           'unboxChar': 'Char', 'resultJ': 'Int', 'resultD': 'Float', 'resultC': 'Char'}


def is_apply(owner, member):
    """A closure application entry (the sites matched to the eco papExtends)."""
    if owner == 'eco/runtime/Closure':
        return member == 'apply' or re.match(r'call(\d|_)', member) is not None or member == 'sat' or member.startswith('sat_')
    return owner == 'eco/program/Fn' and (member.startswith('call_') or member.startswith('boxed_'))


def strip(n):
    return n[1:-1] if n.startswith('"') else n


def norm_fn(name):
    n = strip(name)
    n = re.sub(r'_\$_\d+', '', n)
    n = re.sub(r'~(entry|clo)\d*$|~p\d+$|~v\d+$', '', n)
    n = re.sub(r'\$cap(_n\d+)?', '', n)
    n = re.sub(r'_lambda_\d+', '_lambda', n)
    return n


# ---------------------------------------------------------------- eco side
ECO_FN_RE = re.compile(r'^\s*func\.func (?:private )?@("[^"]+"|[\w$~.-]+)\(')
CALLKIND_RE = re.compile(r'_call_kind = "([a-z_]+)"')


def eco_apply_lists(path):
    """function name -> list of call kinds of its closure applications, in op order."""
    out = {}
    cur = None
    with open(path, errors='replace') as f:
        for line in f:
            m = ECO_FN_RE.match(line)
            if m:
                cur = strip(m.group(1))
                out[cur] = []
                continue
            if cur is None:
                continue
            if '"eco.papExtend"' in line:
                m2 = CALLKIND_RE.search(line)
                out[cur].append(m2.group(1) if m2 else 'no_call_kind')
            elif '"eco.call"(' in line and 'callee = ' not in line:
                out[cur].append('indirect')
    return out


# ---------------------------------------------------------------- jvm side
class Method:
    __slots__ = ('cls', 'name', 'lines')

    def __init__(self, cls, name):
        self.cls = cls
        self.name = name
        self.lines = []


def methods(path):
    cls = None
    cur = None
    with open(path, errors='replace') as f:
        for line in f:
            m = CLASS_RE.match(line)
            if m:
                cls = m.group(1)
                continue
            m = METHOD_RE.match(line)
            if m:
                if cur:
                    yield cur
                cur = Method(cls, strip(m.group(1)))
                continue
            if cur is not None:
                cur.lines.append(line)
    if cur:
        yield cur


def classify_method(m, eco_kinds, counts, patterns, notes):
    is_shape = m.cls is not None and m.cls.startswith('eco/program/shapes/')
    is_entry = m.cls is not None and m.cls.startswith('eco/program/fn/')
    is_fn = m.cls == 'eco/program/Fn'
    defs = {}        # value -> (op, owner, member, line)
    uses = collections.defaultdict(list)   # value -> [(op, owner, member, argpos, line)]
    block_args = set()
    apply_order = []   # line indices of Closure.apply* invokes
    lines = m.lines
    for i, line in enumerate(lines):
        bm = BLOCK_RE.match(line)
        if bm:
            if bm.group(3):
                for v in VAL_RE.findall(bm.group(3)):
                    block_args.add(v)
            continue
        dm = DEF_RE.match(line)
        rest = line
        if dm:
            val, op, rest = dm.group(1), dm.group(2), dm.group(3)
            im = INVOKE_RE.search(rest) if op.startswith('jvm.invoke') else None
            defs[val] = (op, im.group(1) if im else None, strip(im.group(2)) if im else None, i)
        else:
            om = re.match(r'^\s*(jvm\.[a-z_0-9]+)', line)
            if not om:
                continue
            op = om.group(1)
            rest = line[om.end():]
            im = INVOKE_RE.search(rest) if op.startswith('jvm.invoke') else None
        owner = im.group(1) if (op.startswith('jvm.invoke') and im) else None
        member = strip(im.group(2)) if (op.startswith('jvm.invoke') and im) else None
        if owner and member and is_apply(owner, member):
            apply_order.append(i)
        # operands: values in the part before the type signature (strip "-> ..." types and descriptors)
        body = rest.split(' : ')[0] if op != 'jvm.goto' else rest
        body = re.sub(r'"[^"]*"', '', body)
        for pos, v in enumerate(VAL_RE.findall(body)):
            uses[v].append((op, owner, member, pos, i))

    # Map each apply invoke line to an eco call kind.
    ek = eco_kinds.get(m.name) if eco_kinds is not None else None
    apply_kind = {}
    if ek is not None and len(ek) == len(apply_order):
        for idx, li in enumerate(apply_order):
            apply_kind[li] = ek[idx]
        notes['apply_matched'] += len(apply_order)
    else:
        notes['apply_unmatched'] += len(apply_order)

    fn = norm_fn(m.cls.split('/')[-1]) if is_entry else norm_fn(m.name)

    def follow_box(val, depth=0):
        """Cause of a box whose result is `val`."""
        us = uses.get(val, [])
        if not us:
            return ('X1', 'unused')
        best = None
        for (op, owner, member, pos, li) in us:
            if op == 'jvm.checkcast' or op == 'jvm.dup':
                continue
            if op == 'jvm.aastore':
                # aastore %arr[%i], %v: find who consumes the array
                arrline = lines[li]
                am = re.search(r'jvm\.aastore (%[\w.$#-]+)\[', arrline)
                if am and depth < 3:
                    arr = am.group(1)
                    for (op2, owner2, member2, pos2, li2) in uses.get(arr, []):
                        if op2 == 'jvm.aastore':
                            continue
                        c = use_cause(op2, owner2, member2, li2)
                        if c:
                            return c
                    return ('X1', 'aastore-unknown')
                continue
            c = use_cause(op, owner, member, li)
            if c:
                return c
        return ('X1', 'other:' + us[0][0])

    def use_cause(op, owner, member, li):
        if op == 'jvm.return':
            return ('E1', 'entry-result') if is_entry else ('R1', 'return')
        if op in ('jvm.goto', 'jvm.if', 'jvm.ifnull', 'jvm.ifnonnull', 'jvm.if_icmp', 'jvm.if_acmp'):
            return ('J1', 'join')
        if op == 'jvm.putstatic':
            return ('G1', 'global')
        if op == 'jvm.invokespecial_init' and owner and owner.startswith('eco/program/fn/'):
            return ('P1', 'pap-capture')
        if op == 'jvm.putfield' or op == 'jvm.invokespecial_init':
            return ('F1', 'heap-slot')
        if owner is None:
            return None
        if owner == 'eco/runtime/Closure' and member == 'apply':
            return ('W3', 'wide-apply')
        if is_apply(owner, member):
            return ('A1', 'apply-arg[' + apply_kind.get(li, '?') + ']')
        if owner == 'eco/runtime/Closure':
            return ('O1', 'runtime-arg[Closure.' + member + ']')
        if owner.startswith('eco/kernel/'):
            if owner == 'eco/kernel/eco/ValueHash':
                return ('H1', 'hash')
            return ('K1', 'kernel-arg[' + owner.split('/')[-1] + '.' + member + ']')
        if owner == 'eco/runtime/ListOps' or owner == 'eco/runtime/ListBuilder':
            return ('L1', 'listops-arg[' + owner.split('/')[-1] + '.' + member + ']')
        if owner == 'eco/runtime/Rt' and (member.startswith('dbg') or member.startswith('debugToString')):
            return ('D1', 'dbg')
        if owner.startswith('eco/program/P') or owner == 'eco/program/Main':
            return ('C1', 'direct-call-arg')
        if owner == 'eco/runtime/Rt' and member in ('record', 'custom'):
            return ('W1', 'wide-generic-construct[Rt.' + member + ']')
        if owner.startswith('eco/runtime/'):
            return ('O1', 'runtime-arg[' + owner.split('/')[-1] + '.' + member + ']')
        return ('X1', 'other-invoke[' + owner + '.' + member + ']')

    def unbox_cause(val, depth=0):
        if re.match(r'%arg\d+$', val) and val not in defs:
            return ('E2', 'entry-arg') if is_entry else ('M2', 'param')
        if val in block_args:
            return ('J2', 'join')
        d = defs.get(val)
        if d is None:
            return ('X2', 'nodef')
        op, owner, member, li = d
        if op == 'jvm.checkcast' and depth < 4:
            src = VAL_RE.findall(lines[li].split('=', 1)[1].split(' : ')[0])
            if src:
                return unbox_cause(src[0], depth + 1)
        if op == 'jvm.aaload':
            src = VAL_RE.findall(lines[li].split('=', 1)[1].split(' : ')[0])
            if src:
                arr = src[0]
                if re.match(r'%arg\d+$', arr) and is_entry:
                    return ('E2', 'entry-arg')
                ad = defs.get(arr)
                if ad and ad[0] == 'jvm.getfield' and '::@cs ' in lines[ad[3]]:
                    return ('T2', 'template-capture')
                if re.match(r'%arg\d+$', arr):
                    return ('W2', 'wide-args')
                if ad and ad[0] == 'jvm.invokevirtual':
                    return ('W2', 'wide-generic-read')
                return ('X2', 'aaload')
        if op == 'jvm.getfield':
            return ('F2', 'heap-field')
        if op.startswith('jvm.invoke') and owner:
            if is_apply(owner, member):
                return ('A2', 'apply-result[' + apply_kind.get(li, '?') + ']')
            if owner == 'eco/runtime/Closure' and member == 'heldValue':
                return ('T2', 'template-capture')
            if owner.startswith('eco/kernel/'):
                return ('K2', 'kernel-result[' + owner.split('/')[-1] + '.' + member + ']')
            if owner in ('eco/runtime/ListOps', 'eco/runtime/ListBuilder'):
                return ('L2', 'listops-result[' + owner.split('/')[-1] + '.' + member + ']')
            if owner.startswith('eco/program/P'):
                return ('C2', 'direct-call-result')
            if owner.startswith('eco/program/shapes/') or owner.startswith('eco/runtime/shape/') or \
                    owner in ('eco/runtime/Custom', 'eco/runtime/Record', 'eco/runtime/Cons', 'eco/runtime/Tuple2',
                              'eco/runtime/Tuple3', 'eco/runtime/Shape'):
                return ('F2', 'heap-field[' + owner.split('/')[-1] + '.' + member + ']')
            if owner.startswith('eco/runtime/'):
                return ('O2', 'runtime-result[' + owner.split('/')[-1] + '.' + member + ']')
        return ('X2', 'other:' + op)

    for i, line in enumerate(lines):
        if 'jvm.invoke' not in line:
            continue
        bm = BOX_RE.search(line)
        um = None if bm else UNBOX_RE.search(line)
        if not bm and not um:
            continue
        g = [x for x in (bm or um).groups() if x]
        owner, member = g[0], g[1]
        kind = KIND_OF.get(member) or {'java/lang/Long': 'Int', 'java/lang/Double': 'Float',
                                       'eco/runtime/ElmChar': 'Char'}[owner]
        if bm:
            if is_shape:
                cause = ('S1', 'shape-get')
            elif is_fn:
                dm = DEF_RE.match(line)
                c = follow_box(dm.group(1)) if dm else ('X1', 'nodef')
                cause = c if c[0] == 'W3' else ('A1', 'apply-arg[Fn]')
            else:
                dm = DEF_RE.match(line)
                cause = follow_box(dm.group(1)) if dm else ('X1', 'nodef')
            direction = 'box'
        else:
            if is_shape:
                cause = ('S2', 'shape-create')
            elif is_fn:
                cause = ('A2', 'apply-result[Fn]')
            else:
                args = VAL_RE.findall(line.split('(', 1)[1].split(')')[0]) if '(' in line else []
                args = [a for a in args if a != (DEF_RE.match(line).group(1) if DEF_RE.match(line) else None)]
                cause = unbox_cause(args[0]) if args else ('X2', 'noarg')
            direction = 'unbox'
        counts[(direction, cause[0], cause[1], kind)] += 1
        pat = m.cls.split('/')[-1] + '.' + norm_fn(m.name) if is_shape else fn
        if is_shape:
            pat = 'shape-class ' + m.cls.split('/')[-1]
        patterns[(direction, cause[0], cause[1], pat)] += 1



# ---------------------------------------------------------------- driver

import fnmatch
import os
import shutil
import subprocess
import concurrent.futures

REPO = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))


def run_pairs(pairs, label, counts, patterns, notes):
    for jvm, eco in pairs:
        ek = eco_apply_lists(eco) if eco else None
        notes[label, 'programs'] += 1
        n = collections.Counter()
        for m in methods(jvm):
            classify_method(m, ek, counts[label], patterns[label], n)
        notes[label, 'apply_matched'] += n['apply_matched']
        notes[label, 'apply_unmatched'] += n['apply_unmatched']


TWINS_ARGS = []


def lower(jvmc, stamp, src, dst):
    """eco-jvmc src --emit=jvm-mlir -o dst, unless dst is newer than src and made by the same tool."""
    st = dst + '.jvmc'
    try:
        if os.path.getmtime(dst) >= os.path.getmtime(src) and open(st).read() == stamp:
            return None
    except OSError:
        pass
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    tmp = dst + '.tmp.%d' % os.getpid()
    r = subprocess.run([jvmc, src, '--emit=jvm-mlir', '-o', tmp] + TWINS_ARGS, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=600)
    if r.returncode != 0 or not os.path.exists(tmp):
        try:
            os.unlink(tmp)
        except OSError:
            pass
        return 'eco-jvmc exit %d: %s' % (r.returncode, r.stdout.decode('utf-8', 'replace').strip().splitlines()[-1:])
    os.replace(tmp, dst)
    with open(st, 'w') as f:
        f.write(stamp)
    return None


def load_allowlist(spec):
    if spec in (None, 'none'):
        return None
    path, section = spec, 'static'
    if '#' in os.path.basename(spec):
        path, section = spec.rsplit('#', 1)
    with open(path, encoding='utf-8') as f:
        lines = f.read().split('\n')
    body = []
    if path.endswith('.md'):
        inside = found = False
        for l in lines:
            t = l.strip()
            if not inside and t.startswith('```') and t[3:].strip() == 'box-allowlist ' + section:
                inside = found = True
            elif inside and t.startswith('```'):
                inside = False
            elif inside:
                body.append(l)
        if not found:
            raise SystemExit('jvm-box-census-static: %s has no ```box-allowlist %s block' % (path, section))
    else:
        body = lines
    pats = []
    for l in body:
        t = l.split('#', 1)[0].strip()
        if t:
            pats.append(t)
    return pats


def allowed(pats, subject):
    for p in pats:
        # fnmatch treats [..] as a class; the causes contain brackets, so match them literally.
        rx = fnmatch.translate(p.replace('[', '\x00').replace(']', '\x01'))
        if re.match(rx, subject.replace('[', '\x00').replace(']', '\x01'), re.S):
            return p
    return None


def main(argv):
    build = os.path.join(REPO, 'build')
    opts = {'corpus': os.path.join(build, 'test-jvm', 'corpus', 'jvm'),
            'm1': os.path.join(build, 'compiler', 'build-jvm', 'bin', 'eco-compiler-jvm.mlir'),
            'm1_eco': None, 'suites': None,
            'jvmc': os.path.join(build, 'runtime', 'src', 'codegen', 'jvm', 'eco-jvmc'), 'jobs': 6,
            'twins': os.path.join(build, 'jvm', 'eco-runtime.jar'),
            'cache': os.path.join(build, 'test-jvm', 'box-census-static.cache'),
            'out': os.path.join(build, 'test-jvm', 'box-census-static'),
            'allow': os.path.join(REPO, 'design_docs', 'jvm-backend', 'box-allowlist.md') + '#static'}
    it = iter(argv)
    for a in it:
        if a == '--corpus':
            opts['corpus'] = next(it)
        elif a == '--m1':
            opts['m1'] = next(it)
        elif a == '--m1-eco':
            opts['m1_eco'] = next(it)
        elif a == '--suite':
            opts['suites'] = next(it).split(',')
        elif a == '--jvmc':
            opts['jvmc'] = next(it)
        elif a == '--kernel-twins':
            opts['twins'] = next(it)
        elif a == '--jobs':
            opts['jobs'] = int(next(it))
        elif a == '--cache':
            opts['cache'] = next(it)
        elif a == '--out':
            opts['out'] = next(it)
        elif a == '--allowlist':
            opts['allow'] = next(it)
        elif a in ('-h', '--help'):
            print(__doc__)
            return 0
        else:
            print('jvm-box-census-static: unknown argument ' + a, file=sys.stderr)
            return 2
    pats = load_allowlist(opts['allow'])
    # A snapshot of eco-jvmc (it may be rebuilt meanwhile), stamped with the original's path and mtime.
    real = os.path.realpath(opts['jvmc'])
    st = os.stat(real)
    stamp = '%s %d' % (real, int(st.st_mtime))
    os.makedirs(opts['cache'], exist_ok=True)
    snap = os.path.join(opts['cache'], 'eco-jvmc-%d-%d' % (int(st.st_mtime), st.st_size))
    if not os.path.exists(snap):
        shutil.copy2(real, snap + '.tmp')
        os.replace(snap + '.tmp', snap)
    # The kernel twin table: a copy by content in the cache; its hash is part of the stamp.
    text = None
    if opts['twins'] != 'none':
        if opts['twins'].endswith('.jar'):
            import zipfile
            try:
                text = zipfile.ZipFile(opts['twins']).read('META-INF/eco/kernel-twins.tsv')
            except (KeyError, OSError):
                text = None
        else:
            text = open(opts['twins'], 'rb').read()
    if text is None:
        TWINS_ARGS[:] = ['--kernel-twins', 'none']
        stamp += ' twins=none'
    else:
        import hashlib
        sha = hashlib.sha256(text).hexdigest()
        tf = os.path.join(opts['cache'], 'kernel-twins-%s.tsv' % sha[:16])
        if not os.path.exists(tf):
            with open(tf + '.tmp', 'wb') as f:
                f.write(text)
            os.replace(tf + '.tmp', tf)
        TWINS_ARGS[:] = ['--kernel-twins', tf]
        stamp += ' twins=' + sha
    summary = []

    def say(s=''):
        print(s)
        summary.append(s)

    say('Static box census (%s; eco-jvmc %s)' % (__file__, stamp))
    # corpus
    jobs = []
    for suite in sorted(os.listdir(opts['corpus'])) if os.path.isdir(opts['corpus']) else []:
        if opts['suites'] and suite not in opts['suites']:
            continue
        d = os.path.join(opts['corpus'], suite)
        for f in sorted(os.listdir(d)):
            if not f.endswith('.status'):
                continue
            t = f[:-len('.status')]
            with open(os.path.join(d, f)) as fh:
                if fh.read().strip() != 'ok':
                    continue
            src = os.path.join(d, t + '.mlir')
            if not os.path.exists(src):
                continue
            eco = os.path.join(d, t + '.ecoc.mlir')
            jobs.append((suite + '/' + t, src, os.path.join(opts['cache'], 'corpus', suite, t + '.jvm.mlir'),
                         eco if os.path.exists(eco) else None))
    if not jobs:
        say('corpus: no compiled program under %s' % opts['corpus'])
    failures = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=opts['jobs']) as ex:
        futs = {ex.submit(lower, snap, stamp, src, dst): name for (name, src, dst, eco) in jobs}
        for fu in concurrent.futures.as_completed(futs):
            err = fu.result()
            if err:
                failures.append((futs[fu], err))
    bad = {n for n, _ in failures}
    corpus_pairs = [(dst, eco) for (name, src, dst, eco) in jobs if name not in bad]
    counts = collections.defaultdict(collections.Counter)
    patterns = collections.defaultdict(collections.Counter)
    notes = collections.Counter()
    labels = []
    if corpus_pairs:
        run_pairs(corpus_pairs, 'corpus', counts, patterns, notes)
        labels.append('corpus')
    if failures:
        say('corpus: %d programs not lowered (first: %s: %s)' % (len(failures), failures[0][0], failures[0][1]))
    # M1
    m1 = opts['m1']
    if m1 in (None, 'none'):
        say('M1: not requested')
    elif not os.path.exists(m1):
        say('M1: missing (%s); not built here (target eco-compiler-jar / jvm-bootstrap make it)' % m1)
    else:
        dst = os.path.join(opts['cache'], 'm1', os.path.basename(m1).replace('.mlir', '') + '.jvm.mlir')
        err = lower(snap, stamp, m1, dst)
        if err:
            say('M1: not lowered: %s' % err)
        else:
            run_pairs([(dst, opts['m1_eco'])], 'm1', counts, patterns, notes)
            labels.append('m1')
            say('M1: %s (%s)' % (m1, 'with eco text ' + opts['m1_eco'] if opts['m1_eco'] else 'no eco text: apply sites unsplit'))
    # outputs
    out = opts['out']
    os.makedirs(os.path.dirname(out) or '.', exist_ok=True)
    with open(out + '.tsv', 'w') as f:
        f.write('label\tdirection\tcode\tcause\tkind\tcount\n')
        for label in labels:
            for (d, c, cause, k), n in sorted(counts[label].items(), key=lambda kv: (kv[0][0], kv[0][1], -kv[1])):
                f.write(f'{label}\t{d}\t{c}\t{cause}\t{k}\t{n}\n')
    with open(out + '.patterns.tsv', 'w') as f:
        f.write('label\tdirection\tcode\tcause\tpattern\tcount\n')
        for label in labels:
            for (d, c, cause, pat), n in sorted(patterns[label].items(), key=lambda kv: -kv[1]):
                f.write(f'{label}\t{d}\t{c}\t{cause}\t{pat}\t{n}\n')
    violations = []
    for label in labels:
        by = collections.Counter()
        for (d, c, cause, k), n in counts[label].items():
            by[(d, c)] += n
        say()
        say('%s: %d programs; apply sites matched to eco %d, unmatched %d' % (
            label, notes[label, 'programs'], notes[label, 'apply_matched'], notes[label, 'apply_unmatched']))
        say('  total: box %d, unbox %d' % (sum(n for (d, c), n in by.items() if d == 'box'),
                                           sum(n for (d, c), n in by.items() if d == 'unbox')))
        for (d, c), n in sorted(by.items()):
            say('  %-5s %-3s %8d' % (d, c, n))
        if pats is not None:
            causes = collections.Counter()
            for (d, c, cause, k), n in counts[label].items():
                causes['%s %s %s' % (d, c, cause)] += n
            for subj, n in sorted(causes.items()):
                if n and allowed(pats, subj) is None:
                    violations.append((label, subj, n))
    say()
    if pats is None:
        say('Allow-list: none given; no check')
    elif violations:
        say('Allow-list %s: %d counts not allowed:' % (opts['allow'], len(violations)))
        for label, subj, n in violations:
            say('  %-6s %8d  %s' % (label, n, subj))
    else:
        say('Allow-list %s: every count allowed' % opts['allow'])
    say('Files: %s.tsv, %s.patterns.tsv, %s.summary.txt' % (out, out, out))
    with open(out + '.summary.txt', 'w') as f:
        f.write('\n'.join(summary) + '\n')
    return 1 if violations else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
