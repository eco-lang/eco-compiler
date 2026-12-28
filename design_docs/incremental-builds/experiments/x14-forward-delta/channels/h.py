"""usage: h.py [case...]  Builds each case: base (caches), edit (warm, from base's caches), edit clean. Reports."""
import filecmp, glob, hashlib, json, os, re, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
sys.path.insert(0, '/tmp/ic/trace/tools'); sys.dont_write_bytecode = True
import state as S
import importlib; R = '/tmp/ic/review-sound'; sys.path.insert(0, R)
from cases_def import CASES
ECO = '/tmp/ic/bin/eco-cur'; env = dict(os.environ, ECO_HOME=R + '/eco-home')
def build(proj, tag, extra=()):
    cfg = f'{R}/runs/{tag}.cfg.json'; json.dump({'names': {'slicesDump': f'{R}/runs/{tag}.slices'}}, open(cfg, 'w'))
    r = subprocess.run([ECO, 'make', '--optimize', '--stats', *extra, '--config', cfg, f'--output={R}/runs/{tag}.mlir', 'src/A.elm'], cwd=proj, env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=100)
    t = (r.stdout + r.stderr).decode(errors='replace').replace('\r', '\n'); open(f'{R}/runs/{tag}.log', 'w').write(t)
    return r.returncode, t
def fresh(d):
    if os.path.exists(d): os.rename(d, f'{R}/trash/{os.path.basename(d)}-{os.getpid()}')
def write(proj, mods):
    os.makedirs(proj + '/src', exist_ok=True); shutil.copy('/tmp/ic/trace/base/elm.json', proj)
    for m, s in mods.items(): open(f'{proj}/src/{m}.elm', 'w').write(s)
def rows(tag):
    sp, ca = {}, {}
    for l in open(f'{R}/runs/{tag}.slices').read().splitlines():
        c = l.split('\t')
        if c[0] == 'spec': sp[c[2]] = (c[1], c[3], dict(zip(['c1','c2','c3','c4','c5','c5b'], c[4:10])))
        elif c[0] == 'cache': ca[c[1]] = c[2]
    return sp, ca
def md(p): return hashlib.md5(open(p,'rb').read()).hexdigest()
def ecot(p): return {os.path.basename(f): md(f) for f in glob.glob(p + '/eco-stuff/**/*.ecot', recursive=True)}
def recs(p):
    e = S.entries(p); st = S.state(e['state'])[2]
    return {(x['name'], x['key']): x for s in st.values() for x in s['specs'] if x['body']}, S.defs(e['defs'])[1]
def one(name):
    c = CASES[name]; o = [f'\n===== {name}: {c["what"]}']; b = f'{R}/cases/{name}-base'; w = f'{R}/cases/{name}-warm'; k = f'{R}/cases/{name}-clean'
    for d in (b, w, k): fresh(d)
    write(b, c['mods']); rc, t = build(b, name + '-base')
    if rc: return '\n'.join(o + ['BASE FAILS', t[-3000:]])
    subprocess.run(['cp', '-a', b, w], check=True); mods = dict(c['mods'])
    for m, old, new in c['edit']:
        assert mods[m].count(old) == 1, (name, m, old, mods[m].count(old)); mods[m] = mods[m].replace(old, new); open(f'{w}/src/{m}.elm', 'w').write(mods[m])
    write(k, mods); rw, tw = build(w, name + '-warm'); rk, tk = build(k, name + '-clean'); o.append('edited modules: ' + ', '.join(sorted({e[0] for e in c['edit']})))
    if rw or rk: return '\n'.join(o + [f'exit codes: warm {rw}, clean {rk}', tk[-1500:]])
    o.append('output: warm == clean %s, edit == base %s' % (filecmp.cmp(f'{R}/runs/{name}-warm.mlir', f'{R}/runs/{name}-clean.mlir', False), filecmp.cmp(f'{R}/runs/{name}-warm.mlir', f'{R}/runs/{name}-base.mlir', False)))
    a, z = ecot(b), ecot(w); o.append('.ecot changed: ' + (', '.join(sorted(m for m in z if a.get(m) != z[m])) or '-'))
    (ra, da), (rz, dz) = recs(b), recs(w)
    tr = [(z['name'], z['type'], 'new key' if q not in ra else '+'.join(x for x in ('static', 'logged') if ra[q]['body'][x] != z['body'][x])) for q, z in rz.items() if q not in ra or any(ra[q]['body'][x] != z['body'][x] for x in ('static', 'logged'))]
    o += [f'  translated again ({why}): {n} :: {ty}' for n, ty, why in tr]; o += [f'  spec gone: {ra[q]["name"]} :: {ra[q]["type"]}' for q in ra if q not in rz]
    for m in dz:
        if da.get(m) != dz[m]:
            old = da.get(m, {'artefact': '', 'defs': {}, 'seen': 0}); ch = [f"{d}({'/'.join(n for n, i in (('iface',0),('sig',1),('static',2)) if old['defs'].get(d,(0,0,0))[i] != v[i])})" for d, v in dz[m]['defs'].items() if old['defs'].get(d) != v]
            o.append(f"  definitions of {m.split('/')[-1]}: artefact {'same' if old['artefact']==dz[m]['artefact'] else 'CHANGED'}, foreign facts {'same' if old['seen']==dz[m]['seen'] else 'CHANGED'}, defs changed: {', '.join(ch) or 'none'}")
    BS, _ = rows(name + '-base'); sp, ca = rows(name + '-warm'); names = {n for n, _, _ in tr}
    for s in sp:
        if s not in BS: o.append(f'  slice new: {s} in {sp[s][0]}')
        elif sp[s][1] != BS[s][1]: o.append(f"  slice changed: {s} in {sp[s][0]}: {','.join(q for q in sp[s][2] if sp[s][2][q] != BS[s][2][q])}")
    o += [f'  slice gone: {s} in {BS[s][0]}' for s in BS if s not in sp]; o.append('  units generated again: ' + (', '.join(u for u, s in ca.items() if s != 'hit') or '-'))
    return '\n'.join(o)
with ThreadPoolExecutor(4) as ex:
    for r in ex.map(one, sys.argv[1:] or list(CASES)): print(r, flush=True)
