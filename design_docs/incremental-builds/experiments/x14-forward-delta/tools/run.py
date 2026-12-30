"""The edits of the A/B program. usage: run.py ECO [edit...]"""
import filecmp, glob, hashlib, json, os, re, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
sys.path.insert(0, os.path.dirname(__file__)); import state as S
T = '/tmp/ic/trace'; RUN = T + '/runs'; ECO = sys.argv[1]
AREA_OLD = "        Square s ->\n            s * s\n"
EDITS = {
 'none': [],
 'touchA_comment': [('A', "{-| Private to A. -}", "{-| Private to A, of course. -}")],
 'shiftA_comment': [('A', "{-| Private to A. -}", "{-| Private\nto A. -}")],
 'A_private': [('A', "n > 100", "n > 200")],
 'B_comment': [('B', "{-| Small: the inliner copies it into A. -}", "{-| Small: the inliner\ncopies it into A. -}")],
 'a_B_private': [('B', "acc + 11", "acc + 12")],
 'b_B_inlined': [('B', "n * 3 + 7", "n * 3 + 8")],
 'c_B_generic': [('B', "foldTwice f (f x (f x acc)) rest", "foldTwice f (f x acc) rest")],
 'c2_B_generic': [('B', "foldTwice f (f x (f x acc)) rest", "foldTwice f (f x (f x (f x acc))) rest")],
 'f_B_export': [('B', 'count, foldTwice, pick', 'count, extra, foldTwice, pick'), ('B', '{-| Exposed, and too', 'extra : Int -> Int\nextra n =\n    n - 1\n\n\n{-| Exposed, and too')],
 'g_B_signature': [('B', "[] ->\n            f\n", "[] ->\n            g\n")],
 'd_A_newinst': [('A', "describe (Square 3) ]", "describe (Square 3), String.fromFloat (B.foldTwice (\\x acc -> x + acc) 0.5 [ 1.5 ]) ]")],
 'e_B_ctor': [('B', "    | Square Float\n", "    | Square Float\n    | Dot\n"), ('B', AREA_OLD, AREA_OLD + "\n        Dot ->\n            0\n")],
}
env = dict(os.environ, ECO_HOME=T + '/eco-home')
def build(proj, tag, cfg=None):
    cmd = [ECO, 'make', '--optimize', '--stats'] + (['--config', cfg] if cfg else []) + ['--output=' + RUN + '/' + tag + '.mlir', 'src/A.elm']
    r = subprocess.run(cmd, cwd=proj, env=env, stdin=subprocess.DEVNULL, capture_output=True)
    t = (r.stdout + r.stderr).decode(errors='replace').replace('\r', '\n'); open(RUN + '/' + tag + '.log', 'w').write(t)
    if r.returncode: print('FAIL', tag, t[-1500:])
    return t
def apply(proj, name):
    for m, a, b in EDITS[name]:
        p = f'{proj}/src/{m}.elm'; s = open(p).read(); assert s.count(a) == 1, (name, a, s.count(a)); open(p, 'w').write(s.replace(a, b))
def fresh(d):
    if os.path.exists(d): os.makedirs(T + '/trash', exist_ok=True); os.rename(d, f'{T}/trash/{os.path.basename(d)}-{os.getpid()}')
def files(proj): return {os.path.relpath(f, proj + '/eco-stuff'): (hashlib.md5(open(f, 'rb').read()).hexdigest(), os.stat(f).st_mtime_ns) for f in glob.glob(proj + '/eco-stuff/**/*', recursive=True) if os.path.isfile(f)}
def dumpcfg(tag):
    p = f'{RUN}/{tag}.cfg.json'; json.dump({'names': {'slicesDump': f'{RUN}/{tag}.slices'}}, open(p, 'w')); return p
def rows(tag):
    sp, ca = {}, {}
    for l in open(f'{RUN}/{tag}.slices').read().splitlines():
        c = l.split('\t')
        if c[0] == 'spec': sp[c[2]] = dict(unit=c[1], slice=c[3], parts=dict(zip(['c1','c2','c3','c4','c5','c5b'], c[4:10])))
        elif c[0] == 'cache': ca[c[1]] = c[2]
    return sp, ca
def lines(t): return [l for l in t.splitlines() if re.match(r'(STATE|CACHE|ASKED|DEFINITIONS|UNITS|SWEEP|Success)', l)]

base = RUN + '/base'; fresh(base); shutil.copytree(T + '/base', base)
print('BASE'); print('\n'.join(lines(build(base, 'base', dumpcfg('base')))))
B = S.state(S.entries(base)['state'])[2]; BD = S.defs(S.entries(base)['defs'])[1]; BF = files(base); BS, _ = rows('base')
def recs(st): return {(x['name'], x['key']): x for s in st.values() for x in s['specs'] if x['body']}
def one(name):
    out = [f'\n===== {name}']
    p = f'{RUN}/{name}'; fresh(p); subprocess.run(['cp', '-a', base, p], check=True); apply(p, name)
    t = build(p, name, dumpcfg(name)); out += lines(t)
    q = f'{RUN}/{name}-clean'; fresh(q); shutil.copytree(T + '/base', q); apply(q, name); build(q, name + '-clean')
    out.append('identical to clean: %s   differs from base: %s' % (filecmp.cmp(f'{RUN}/{name}.mlir', f'{RUN}/{name}-clean.mlir', False), not filecmp.cmp(f'{RUN}/{name}.mlir', f'{RUN}/base.mlir', False)))
    F = files(p)
    out.append('files written: ' + ', '.join(sorted(re.sub(r'.*/(key|frag|man)/', r'\1/', f) + ('' if f in BF and BF[f][0] != F[f][0] else ' (new)' if f not in BF else ' (same bytes)') for f in F if f not in BF or F[f] != BF[f])))
    e = S.entries(p); N = S.state(e['state'])[2]; a, b = recs(B), recs(N)
    out.append('state==clean state: %s  defs==clean defs: %s' % (e['state'] == S.entries(q)['state'], e['defs'] == S.entries(q)['defs']))
    out.append('sections whose bytes differ: ' + (', '.join(h or '(accessors)' for h in N if h not in B or N[h]['bytes'] != B[h]['bytes']) or '-'))
    for k in b:
        if k not in a: out.append('  translated (new key): %s :: %s' % (b[k]['name'], b[k]['type']))
        else:
            why = [w for w in ('static', 'logged') if a[k]['body'][w] != b[k]['body'][w]]
            if why: out.append('  translated (%s): %s :: %s   item %s' % ('+'.join(why), b[k]['name'], b[k]['type'], 'same' if a[k]['body']['blob'] == b[k]['body']['blob'] else 'changed'))
    for k in a:
        if k not in b: out.append('  gone: %s :: %s' % (a[k]['name'], a[k]['type']))
    D = S.defs(e['defs'])[1]
    for m in D:
        o = BD.get(m)
        if o != D[m]:
            ch = [f"{d}({'/'.join(n for n, i in (('iface',0),('sig',1),('static',2)) if o['defs'].get(d,(0,0,0))[i] != v[i])})" for d, v in D[m]['defs'].items() if o['defs'].get(d) != v]
            out.append(f"  definitions entry {m}: artefact {'same' if o['artefact']==D[m]['artefact'] else 'CHANGED'}, seen {'same' if o['seen']==D[m]['seen'] else 'CHANGED'}, defs changed: {', '.join(ch) or 'none'}")
    sp, ca = rows(name)
    out.append('units not found: ' + (', '.join(u for u, s in ca.items() if s != 'hit') or '-'))
    for s in sp:
        if s not in BS: out.append(f'  slice new: {s} in {sp[s]["unit"]}')
        elif sp[s]['slice'] != BS[s]['slice']: out.append(f"  slice changed: {s} in {sp[s]['unit']}: {','.join(c for c in sp[s]['parts'] if sp[s]['parts'][c] != BS[s]['parts'][c])}")
    out += [f'  slice gone: {s}' for s in BS if s not in sp]
    out.append(f'  specs sliced: {len(sp)}')
    return '\n'.join(out)
todo = sys.argv[2:] or list(EDITS)
with ThreadPoolExecutor(5) as ex:
    for r in ex.map(one, todo): print(r, flush=True)
