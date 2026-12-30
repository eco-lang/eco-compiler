"""defs.py OUTDIR case...: what changed in the definitions file between base and warm: header, joint hashes, facts per definition."""
import sys
sys.dont_write_bytecode = True
sys.path.insert(0, '/tmp/ic/trace/tools')
import state as S
for c in sys.argv[2:]:
    out = []
    h = []
    for k in ('base', 'warm'):
        e = S.entries(f'{sys.argv[1]}/cases/{c}-{k}'); d = S.defs(e['defs']); h.append(d)
    a, z = h
    out.append(f'## {c}: header {"same" if a[0] == z[0] else "CHANGED"}')
    for m, v in z[1].items():
        o = a[1].get(m)
        if o is None: out.append(f'  {m}: new'); continue
        ch = []
        for n, f in v['defs'].items():
            g = o['defs'].get(n)
            if g is None: ch.append(n + '(new)')
            elif g != f: ch.append(n + '(' + '/'.join(t for t, x, y in zip(('iface', 'sig', 'static'), g, f) if x != y) + ')')
        ch += [n + '(gone)' for n in o['defs'] if n not in v['defs']]
        if o['artefact'] != v['artefact'] or o['seen'] != v['seen'] or ch:
            out.append(f"  {m}: artefact {'same' if o['artefact'] == v['artefact'] else 'CHANGED'}, foreign facts {'same' if o['seen'] == v['seen'] else 'CHANGED'}; {', '.join(ch) or 'no definition changed'}")
    print('\n'.join(out))
