#!/usr/bin/env python3
"""Bytecode census of java.lang.String-as-Elm-value sites in eco-runtime.jar.

Input: javap -c -p output of every class in the jar (javap.txt).
Output (TSV, stdout dir given as argv[2]):
  methods.tsv  class, method, kind(kernel-entry|runtime|helper), seeds..., touched(direct|intra|none)
  modules.tsv  per top-level class: kernel entries, entries touching strings
Seeds per method body:
  cast      checkcast java/lang/String
  inst      instanceof java/lang/String
  conv      call to a String/Elm boundary helper (Rt.str, Rt.fromJavaString, Str.in, Str.out,
            Rt.string*, HttpText.*String*)
  jsret     a java.lang.String (ldc or a call returning String) flowing straight into areturn
            from a method declared to return Object, or into aastore  (heuristic)
  jstr      any invoke on java/lang/String or java/lang/StringBuilder (string work at all)
"touched" = direct seeds (cast/inst/conv/jsret) in the method, or (intra) it calls a method of
the same top-level class that is touched (fixpoint).
"""
import re, sys, collections, os

src, outdir = sys.argv[1], sys.argv[2]
cls = None
meth = None
methods = collections.OrderedDict()  # (cls, sig) -> dict
hdr = re.compile(r'^(?:public |private |protected |static |final |abstract |synchronized |native |strictfp |default )*'
                 r'(?:<[^>]*> )?([\w.$\[\]<>?, ]+?) ([\w$<>]+)\(([^)]*)\)')
CONV = re.compile(r'Method (eco/runtime/Rt\.(str|fromJavaString|string\w*)|eco/kernel/elm/Str\.(in|out)|'
                  r'eco/kernel/io/http/HttpText\.\w*)[:(]')
prev = None
with open(src) as f:
    for line in f:
        line = line.rstrip('\n')
        m = re.match(r'^(?:public |final |abstract |sealed |non-sealed )*(?:class|interface|enum|record) ([\w.$]+)', line)
        if m and not line.startswith(' '):
            cls = m.group(1); meth = None; prev = None; continue
        if line.startswith('  ') and not line.startswith('   ') and line.endswith(';') and '(' in line:
            s = line.strip()
            mm = hdr.match(s)
            if mm:
                ret, name, args = mm.group(1), mm.group(2), mm.group(3)
                key = (cls, name + '(' + args + ')')
                meth = methods.setdefault(key, dict(ret=ret, name=name, args=args,
                    public='public' in s.split('(')[0], static=' static ' in (' ' + s.split('(')[0] + ' '),
                    cast=0, inst=0, conv=0, jsret=0, jstr=0, calls=set(), sdesc=('java.lang.String' in s)))
                prev = None
                continue
        if meth is None or not re.match(r'^\s+\d+: ', line):
            continue
        ins = line.split(':', 1)[1].strip()
        op = ins.split()[0]
        if op == 'checkcast' and ins.endswith('class java/lang/String'):
            meth['cast'] += 1
        if op == 'instanceof' and ins.endswith('class java/lang/String'):
            meth['inst'] += 1
        if CONV.search(ins):
            meth['conv'] += 1
        if op.startswith('invoke') and ('java/lang/String.' in ins or 'java/lang/StringBuilder.' in ins):
            meth['jstr'] += 1
        if op in ('areturn', 'aastore') and prev is not None:
            pins = prev
            if ('// String ' in pins and pins.split()[0].startswith('ldc')) or \
               (pins.split()[0].startswith('invoke') and pins.endswith(')Ljava/lang/String;')):
                if op == 'aastore' or meth['ret'] == 'java.lang.Object':
                    meth['jsret'] += 1
        mc = re.search(r'// (?:Interface)?Method (?:([\w/$]+)\.)?([\w$<>"]+):', ins)
        if mc and op.startswith('invoke'):
            meth['calls'].add(((mc.group(1) or cls.replace('.', '/')).replace('/', '.'), mc.group(2)))
        prev = ins

def top(c):
    return c.split('$')[0]

# direct
for k, m in methods.items():
    m['direct'] = (m['cast'] + m['inst'] + m['conv'] + m['jsret']) > 0
    m['touched'] = m['direct']
# intra-class fixpoint by name (overloads merged)
byname = collections.defaultdict(list)
for (c, sig), m in methods.items():
    byname[(c, m['name'])].append(m)
changed = True
while changed:
    changed = False
    for (c, sig), m in methods.items():
        if m['touched']:
            continue
        for (cc, nn) in m['calls']:
            if top(cc) != top(c):
                continue
            if any(x['touched'] for x in byname.get((cc, nn), [])):
                m['touched'] = True; changed = True; break

# transitive: through any eco.kernel.* method (not eco.runtime hubs, which are counted separately)
for k, m in methods.items():
    m['trans'] = m['touched']
changed = True
while changed:
    changed = False
    for (c, sig), m in methods.items():
        if m['trans']:
            continue
        for (cc, nn) in m['calls']:
            if not cc.startswith('eco.kernel.'):
                continue
            if any(x['trans'] for x in byname.get((cc, nn), [])):
                m['trans'] = True; changed = True; break

def kind(c, m):
    if re.match(r'eco\.kernel\.(elm|eco)\.[A-Z]\w*$', c) and m['public'] and m['static'] and m['name'] not in ('<clinit>', 'main'):
        return 'kernel-entry'
    if c.startswith('eco.runtime'):
        return 'runtime'
    return 'helper'

os.makedirs(outdir, exist_ok=True)
with open(os.path.join(outdir, 'bc-methods.tsv'), 'w') as o:
    o.write('class\tmethod\tkind\tcast\tinstanceof\tconv\tjsret\tjstr\tstring_in_descriptor\ttouched\n')
    for (c, sig), m in methods.items():
        t = 'direct' if m['direct'] else ('intra' if m['touched'] else 'none')
        if t == 'none' and m['jstr'] == 0:
            continue
        o.write(f"{c}\t{sig}\t{kind(c, m)}\t{m['cast']}\t{m['inst']}\t{m['conv']}\t{m['jsret']}\t{m['jstr']}\t{int(m['sdesc'])}\t{t}\n")
mods = collections.OrderedDict()
for (c, sig), m in methods.items():
    t = top(c)
    d = mods.setdefault(t, dict(entries=0, touched=0, trans=0, sdesc=0, meth_touched=0, cast=0, inst=0, conv=0, jsret=0))
    if kind(c, m) == 'kernel-entry':
        d['entries'] += 1
        d['touched'] += int(m['touched'])
        d['trans'] += int(m['trans'])
        d['sdesc'] += int(m['sdesc'])
    d['meth_touched'] += int(m['touched'])
    for x in ('cast', 'inst', 'conv', 'jsret'):
        d[x] += m[x]
with open(os.path.join(outdir, 'bc-modules.tsv'), 'w') as o:
    o.write('class\tkernel_entries\tentries_touching_strings\tentries_touching_transitively\tentries_with_String_in_descriptor\tall_methods_touching\tcasts\tinstanceofs\tconv_calls\tjsret\n')
    for t, d in sorted(mods.items()):
        if d['meth_touched'] == 0 and d['entries'] == 0:
            continue
        o.write(f"{t}\t{d['entries']}\t{d['touched']}\t{d['trans']}\t{d['sdesc']}\t{d['meth_touched']}\t{d['cast']}\t{d['inst']}\t{d['conv']}\t{d['jsret']}\n")
tot = collections.Counter()
for (c, sig), m in methods.items():
    k = kind(c, m)
    tot[k + ':all'] += 1
    if m['touched']:
        tot[k + ':touched'] += 1
    if m['trans']:
        tot[k + ':transitive'] += 1
    if m['sdesc'] and k == 'kernel-entry':
        tot['kernel-entry:String-descriptor'] += 1
    for x in ('cast', 'inst', 'conv', 'jsret'):
        tot[x] += m[x]
for k, v in sorted(tot.items()):
    print(k, v)
