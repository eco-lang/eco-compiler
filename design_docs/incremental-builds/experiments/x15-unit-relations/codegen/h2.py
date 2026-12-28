"""usage: h.py CASES.py OUTDIR [case...]
Each case: base build (fills caches), warm build of the edited program, clean build of the edited program.
CASES.py defines CASES[name] = dict(what=str, mods={module: source}, edit=[(module, old, new)]), old must occur once.
Optional per case: flags=[...] (default ['--optimize']; [] is development mode), config={...} (merged into the config file).
`from h import main` gives main(imports, body): source of a module A that has `results : Int -> List String` in body.
Reports: warm == clean, whether the output changed, which modules were compiled, which specs were translated, which
slices (and components) changed, which units were generated, each with its DISTANCE from the edited modules."""
import filecmp, glob, hashlib, importlib.util, json, os, re, shutil, struct, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
sys.dont_write_bytecode = True
sys.path.insert(0, '/tmp/ic/trace/tools')
import state as S
ECO = '/tmp/ic/bin/eco-cur'
MAIN = '''port module A exposing (main)

%s
import Platform


port out : String -> Cmd msg


%s


main : Program Int Int ()
main =
    Platform.worker
        { init = \\n -> ( n, out (String.join "," (results n)) )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }
'''
def main(imports, body): return MAIN % ('\n'.join('import ' + i for i in imports), body.strip('\n'))

def frags(path):
    """The fragments of a bundle (CGEN_117): (kind, bucket, name) -> bytes"""
    b = open(path, 'rb').read(); assert b[:4] == b'ECOB'; n = struct.unpack_from('<I', b, 8)[0]; p = 12; out = {}
    for _ in range(n):
        k, bu, ln = struct.unpack_from('<III', b, p); p += 12; nm = b[p:p + ln].decode(); p += ln; off, le = struct.unpack_from('<QQ', b, p); p += 32; out[(k, bu, nm)] = b[off:off + le]
    return out

def run(casefile, R, names):
    R = os.path.abspath(R)
    for d in ('runs', 'cases', 'trash'): os.makedirs(f'{R}/{d}', exist_ok=True)
    if not os.path.exists(R + '/eco-home'): subprocess.run(['cp', '-a', '/tmp/ic/eco-home', R + '/eco-home'], check=True)
    env = dict(os.environ, ECO_HOME=R + '/eco-home')
    spec = importlib.util.spec_from_file_location('cases', casefile); m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m); CASES = m.CASES
    def build(c, proj, tag):
        cfg = f'{R}/runs/{tag}.cfg.json'; j = json.loads(json.dumps(c.get('config', {}))); j.setdefault('names', {})['slicesDump'] = f'{R}/runs/{tag}.slices'; json.dump(j, open(cfg, 'w'))
        r = subprocess.run([ECO, 'make', *c.get('flags', ['--optimize']), '--stats', '--config', cfg, f'--output={R}/runs/{tag}.mlir', 'src/A.elm'], cwd=proj, env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=100)
        t = (r.stdout + r.stderr).decode(errors='replace').replace('\r', '\n'); open(f'{R}/runs/{tag}.log', 'w').write(t)
        return r.returncode, t
    def fresh(d):
        if os.path.exists(d): os.rename(d, f'{R}/trash/{os.path.basename(d)}-{os.getpid()}')
    def write(proj, mods):
        os.makedirs(proj + '/src', exist_ok=True); (lambda j: (j["dependencies"]["direct"].update({"elm/bytes":"1.0.8"}), json.dump(j,open(proj+"/elm.json","w"))))(json.load(open("/tmp/ic/trace/base/elm.json")))
        for k, s in mods.items(): open(f'{proj}/src/{k}.elm', 'w').write(s)
    def rows(tag):
        sp, ca = {}, {}
        for l in open(f'{R}/runs/{tag}.slices').read().splitlines():
            c = l.split('\t')
            if c[0] == 'spec': sp[c[2]] = (c[1], c[3], dict(zip(['c1','c2','c3','c4','c5','c5b'], c[4:10])))
            elif c[0] == 'cache': ca[c[1]] = c[2]
        return sp, ca
    md = lambda p: hashlib.md5(open(p, 'rb').read()).hexdigest()
    ecot = lambda p, ext: {os.path.splitext(os.path.basename(f))[0].replace('-', '.'): md(f) for f in glob.glob(f'{p}/eco-stuff/**/*.{ext}', recursive=True)}
    def recs(p):
        e = S.entries(p); st = S.state(e['state'])[2]
        return {(x['name'], x['key']): x for s in st.values() for x in s['specs'] if x['body']}, S.defs(e['defs'])[1]
    def one(name):
        c = CASES[name]; o = [f'\n===== {name}: {c["what"]}']; b, w, k = (f'{R}/cases/{name}-{x}' for x in ('base', 'warm', 'clean'))
        for d in (b, w, k): fresh(d)
        write(b, c['mods']); rc, t = build(c, b, name + '-base')
        if rc: return '\n'.join(o + ['BASE FAILS', re.sub(r'(?s)\[gc.*', '', t)[-3000:]])
        subprocess.run(['cp', '-a', b, w], check=True); mods = dict(c['mods'])
        for m_, old, new in c['edit']:
            assert mods[m_].count(old) == 1, (name, m_, old, mods[m_].count(old)); mods[m_] = mods[m_].replace(old, new)
        for m_ in mods:
            if mods[m_] != c['mods'][m_]: open(f'{w}/src/{m_}.elm', 'w').write(mods[m_])
        write(k, mods); rw, tw = build(c, w, name + '-warm'); rk, tk = build(c, k, name + '-clean')
        edited = {e[0] for e in c['edit']}; o.append('edited: ' + ', '.join(sorted(edited)))
        if rw or rk:
            i = tk.find('\n-- '); return '\n'.join(o + [f'exit codes: warm {rw}, clean {rk}', tk[i:i + 1200]])
        imp = {q: {i for i in re.findall(r'(?m)^import ([\w.]+)', s) if i in mods} for q, s in mods.items()}
        def up(q, seen=()):
            r = set(imp[q])
            for i in imp[q]:
                if i not in seen: r |= up(i, (*seen, q))
            return r
        def dist(unit):
            mm = re.match(r'author/project:([\w.]+)#', unit)
            if not mm: return 'PACKAGE/POOL'
            q = mm.group(1)
            if q not in imp: return '?'
            if q in edited: return 'edited itself'
            if imp[q] & edited: return 'direct importer'
            if up(q) & edited: return 'INDIRECT importer'
            if any(q in up(e) for e in edited): return 'IMPORTED BY the edited module'
            return 'NO IMPORT PATH'
        o.append('output: warm == clean %s, edit == base %s' % (filecmp.cmp(f'{R}/runs/{name}-warm.mlir', f'{R}/runs/{name}-clean.mlir', False), filecmp.cmp(f'{R}/runs/{name}-warm.mlir', f'{R}/runs/{name}-base.mlir', False)))
        for ext in ('eci', 'ecot'):
            a, z = ecot(b, ext), ecot(w, ext); o.append(f'.{ext} changed: ' + (', '.join(sorted(q for q in z if a.get(q) != z[q])) or '-'))
        mt = {q: os.stat(f).st_mtime_ns for f in glob.glob(f'{b}/eco-stuff/**/*.ecot', recursive=True) for q in [os.path.basename(f)]}
        mw = {q: os.stat(f).st_mtime_ns for f in glob.glob(f'{w}/eco-stuff/**/*.ecot', recursive=True) for q in [os.path.basename(f)]}
        o.append('.ecot rewritten (module compiled): ' + (', '.join(sorted(q for q in mw if mt.get(q) != mw[q])) or '-'))
        try:
            (ra, da), (rz, dz) = recs(b), recs(w)
            tr = [(z['name'], z['type'], 'new key' if q not in ra else '+'.join(x for x in ('static', 'logged') if ra[q]['body'][x] != z['body'][x])) for q, z in rz.items() if q not in ra or any(ra[q]['body'][x] != z['body'][x] for x in ('static', 'logged'))]
            o += [f'  translated again ({why}): {n} :: {ty[:150]}' for n, ty, why in tr]; o += [f'  spec gone: {ra[q]["name"]} :: {ra[q]["type"][:150]}' for q in ra if q not in rz]
        except Exception as e: o.append(f'  (state file not decoded: {e!r})')
        BS, _ = rows(name + '-base'); sp, ca = rows(name + '-warm')
        for s in sp:
            if s not in BS: o.append(f'  slice new: {s} in {sp[s][0]}')
            elif sp[s][1] != BS[s][1]: o.append(f"  slice changed: {s} in {sp[s][0]}: {','.join(q for q in sp[s][2] if sp[s][2][q] != BS[s][2][q])}")
            if s in BS and BS[s][0] != sp[s][0]: o.append(f'  slice moved: {s} from {BS[s][0]} to {sp[s][0]}')
        o += [f'  slice gone: {s} in {BS[s][0]}' for s in BS if s not in sp]
        fb, fw = frags(f'{R}/runs/{name}-base.mlir'), frags(f'{R}/runs/{name}-warm.mlir')
        def same(u):
            nm, bu = u.rsplit('#', 1); q = [x for x in fw if x[1] == int(bu) and (x[2] == nm or x[2].endswith(nm) or (not x[2] and nm in ('typedesc', 'hoisted')))]
            if len(q) != 1: q = [x for x in q if x[2] == nm]
            if len(q) != 1: return 'fragment ?'
            return 'NEW UNIT' if q[0] not in fb else 'fragment IDENTICAL' if fb[q[0]] == fw[q[0]] else 'fragment differs'
        o += [f'  UNIT generated: {u}  [{dist(u)}]  {same(u)}' for u, s in ca.items() if s != 'hit'] or ['  no unit generated']
        nd = [x for x in fw if fb.get(x) != fw[x]]; o.append(f'  fragments that differ from the base: {len(nd)} of {len(fw)}: ' + ', '.join(f'{x[2] or x[0]}#{x[1]}' for x in nd))
        return '\n'.join(o)
    with ThreadPoolExecutor(3) as ex:
        for r in ex.map(one, names or list(CASES)): print(r, flush=True)
if __name__ == '__main__': run(sys.argv[1], sys.argv[2], sys.argv[3:])
