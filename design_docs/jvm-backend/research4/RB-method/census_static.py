#!/usr/bin/env python3
"""RB-boxing static census: every primitive box and unbox in generated JVM code, classified by cause.

Usage: census_static.py [--label L] [--tsv OUT.tsv] [--patterns OUT.tsv] PAIR...
  PAIR is  JVM.mlir[:ECO.mlir]  -- the SSA-form jvm dialect (eco-jvmc --emit=jvm-mlir) and,
  optionally, the pretty eco text of the same program (ecoc --emit=mlir), used to split closure
  application sites by the papExtend's `_call_kind` and to tell eco.box (in the compiler's MLIR)
  from boxes the lowering adds.
  A PAIR may also be @LIST, a file with one PAIR per line.

Counted ops (generated code only; the runtime and kernel jars are not scanned):
  box:   Rt.boxInt / boxFloat / boxChar, Long.valueOf, Double.valueOf, ElmChar.of
  unbox: Rt.unboxInt / unboxFloat / unboxChar, Long.longValue, Double.doubleValue, ElmChar.code
Bool (Rt.boxBool/unboxBool) is not a box: True/False are the two canonical Boolean constants.

Classification rules (first rule that matches wins), written down in RB-boxing.md section 2:
  BOX (by where the boxed value goes; follows aastore into an Object[] to that array's consumer)
   S1 shape-get          op inside a generated shape class (eco/program/shapes/*): the generic get(i)
   E1 entry-result       inside a `~entry` method, value returned
   A1 apply-arg[kind]    operand of Closure.apply1..4 / apply(Object[]) (kind = eco papExtend _call_kind,
                         `indirect` for an indirect eco.call, `?` when unmatched)
   P1 pap-capture        stored into the Object[] given to Closure.create, or given to Closure.patchSelf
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
   E2 entry-arg          aaload from the `~entry` method's Object[] argument
   A2 apply-result[kind] result of Closure.apply*
   T2 template-capture   aaload from Closure.applied (inline list templates reading a capture)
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
"""
import re
import sys
import collections

BOX_RE = re.compile(r'@"(eco/runtime/Rt)"::@(boxInt|boxFloat|boxChar)\(|@"(java/lang/Long)"::@(valueOf)\(|'
                    r'@"(java/lang/Double)"::@(valueOf)\(|@"(eco/runtime/ElmChar)"::@(of)\(')
UNBOX_RE = re.compile(r'@"(eco/runtime/Rt)"::@(unboxInt|unboxFloat|unboxChar)\(|@"(java/lang/Long)"::@(longValue)\(|'
                      r'@"(java/lang/Double)"::@(doubleValue)\(|@"(eco/runtime/ElmChar)"::@(code)\(')
DEF_RE = re.compile(r'^\s*(%[\w.$#-]+)\s*=\s*(jvm\.[a-z_0-9]+)(.*)$')
INVOKE_RE = re.compile(r'@"([^"]+)"::@("[^"]+"|[\w$<>~.-]+)')
VAL_RE = re.compile(r'%[\w.$#-]+')
BLOCK_RE = re.compile(r'^\s*\^(bb\d+)(\((.*)\))?:')
CLASS_RE = re.compile(r'^\s*jvm\.class @"([^"]+)"')
METHOD_RE = re.compile(r'^\s*jvm\.method @("[^"]+"|[\w$~.<>-]+) "([^"]*)"')

KIND_OF = {'boxInt': 'Int', 'boxFloat': 'Float', 'boxChar': 'Char', 'unboxInt': 'Int', 'unboxFloat': 'Float',
           'unboxChar': 'Char'}


def strip(n):
    return n[1:-1] if n.startswith('"') else n


def norm_fn(name):
    n = strip(name)
    n = re.sub(r'_\$_\d+', '', n)
    n = re.sub(r'~(entry|clo)\d*$', '', n)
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
    is_entry = m.name.endswith('~entry')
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
        if owner == 'eco/runtime/Closure' and member and member.startswith('apply'):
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

    fn = norm_fn(m.name)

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
        if op == 'jvm.putfield' or op == 'jvm.invokespecial_init':
            return ('F1', 'heap-slot')
        if owner is None:
            return None
        if owner == 'eco/runtime/Closure':
            if member.startswith('apply'):
                return ('A1', 'apply-arg[' + apply_kind.get(li, '?') + ']')
            if member in ('create', 'patchSelf'):
                return ('P1', 'pap-capture')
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
        if val in block_args:
            return ('J2', 'join')
        if re.match(r'%arg\d+$', val) and val not in defs:
            return ('E2', 'entry-arg') if is_entry else ('M2', 'param')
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
                if ad and ad[0] == 'jvm.getfield' and 'Closure"::@applied' in lines[ad[3]]:
                    return ('T2', 'template-capture')
                if re.match(r'%arg\d+$', arr):
                    return ('W2', 'wide-args')
                if ad and ad[0] == 'jvm.invokevirtual':
                    return ('W2', 'wide-generic-read')
                return ('X2', 'aaload')
        if op == 'jvm.getfield':
            return ('F2', 'heap-field')
        if op.startswith('jvm.invoke') and owner:
            if owner == 'eco/runtime/Closure' and member.startswith('apply'):
                return ('A2', 'apply-result[' + apply_kind.get(li, '?') + ']')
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
            else:
                dm = DEF_RE.match(line)
                cause = follow_box(dm.group(1)) if dm else ('X1', 'nodef')
            direction = 'box'
        else:
            if is_shape:
                cause = ('S2', 'shape-create')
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


def run(pairs):
    counts = collections.Counter()
    patterns = collections.Counter()
    notes = collections.Counter()
    for p in pairs:
        if ':' in p:
            jvm, eco = p.split(':', 1)
        else:
            jvm, eco = p, None
        ek = eco_apply_lists(eco) if eco else None
        notes['programs'] += 1
        for m in methods(jvm):
            classify_method(m, ek, counts, patterns, notes)
    return counts, patterns, notes


def main(argv):
    label = 'census'
    tsv = None
    pat_out = None
    pairs = []
    it = iter(argv)
    for a in it:
        if a == '--label':
            label = next(it)
        elif a == '--tsv':
            tsv = next(it)
        elif a == '--patterns':
            pat_out = next(it)
        elif a.startswith('@'):
            with open(a[1:]) as f:
                pairs += [l.strip() for l in f if l.strip()]
        else:
            pairs.append(a)
    counts, patterns, notes = run(pairs)
    rows = sorted(counts.items(), key=lambda kv: (kv[0][0], kv[0][1], -kv[1]))
    if tsv:
        with open(tsv, 'w') as f:
            f.write('label\tdirection\tcode\tcause\tkind\tcount\n')
            for (d, c, cause, k), n in rows:
                f.write(f'{label}\t{d}\t{c}\t{cause}\t{k}\t{n}\n')
    if pat_out:
        with open(pat_out, 'w') as f:
            f.write('label\tdirection\tcode\tcause\tpattern\tcount\n')
            for (d, c, cause, pat), n in sorted(patterns.items(), key=lambda kv: -kv[1]):
                f.write(f'{label}\t{d}\t{c}\t{cause}\t{pat}\t{n}\n')
    # summary by code
    by = collections.Counter()
    for (d, c, cause, k), n in counts.items():
        by[(d, c)] += n
    print(f'# {label}: programs={notes["programs"]} apply sites matched to eco={notes["apply_matched"]} '
          f'unmatched={notes["apply_unmatched"]}')
    for (d, c), n in sorted(by.items()):
        print(f'{d}\t{c}\t{n}')
    print('total box', sum(n for (d, c), n in by.items() if d == 'box'),
          'unbox', sum(n for (d, c), n in by.items() if d == 'unbox'))


if __name__ == '__main__':
    main(sys.argv[1:])
