"""Decodes the solver's state file, the definitions file and the unit records of a project's mlir-cache.
Formats: SpecState.elm encode/encodeSection, DefFacts.elm encode, Store.elm encodeEntry, UnitRecord.elm encode."""
import glob, os, struct, sys, hashlib

class R:
    def __init__(s, b): s.b, s.p = b, 0
    def u(s):
        n = sh = 0
        while True:
            c = s.b[s.p]; s.p += 1
            n |= (c & 127) << sh; sh += 7
            if c < 128: return n
    def lst(s, f): return [f() for _ in range(s.u())]
    def text(s):
        n = s.u(); r = s.b[s.p:s.p+n].decode(); s.p += n; return r
    def raw(s, n): r = s.b[s.p:s.p+n]; s.p += n; return r
    def h(s): a, b = struct.unpack('<dd', s.raw(16)); return (int(a), int(b))
    def row(s): return (s.u(), s.lst(s.u), s.lst(s.u), s.lst(s.u))

def section(b):
    r = R(b)
    strings = r.lst(r.text); rows = r.lst(r.row); outside = r.lst(r.h)
    names, static, specs = [], (0, 0), []
    for _ in range(r.u()):
        fl = r.u()
        if not fl & 1: names = r.lst(r.u)
        filing = r.u(); key = r.h(); body = None
        if fl & 2:
            if not fl & 4: static = r.h()
            reads = r.lst(r.u)
            logged = r.h() if reads else (0, 0)
            brows = r.lst(r.u); bstr = r.lst(r.u); bspecs = r.lst(r.u); edges = r.u(); lams = r.u()
            blob = r.raw(r.u())
            body = dict(static=static, reads=[strings[i] for i in reads], logged=logged, specs=bspecs, edges=edges, blob=hashlib.md5(blob).hexdigest())
        specs.append(dict(name='.'.join(strings[i] for i in names[2:]) if len(names) == 4 else '.' + strings[names[0]], key=key, type=show(strings, rows, filing), body=body))
    return dict(specs=specs, bytes=b, outside=outside)

def show(ss, rows, i, d=0):
    base = ['Int', 'Float', 'Bool', 'Char', 'String', '()']
    if i < 6: return base[i]
    t, ns, st, ks = rows[i]
    f = lambda k: show(ss, rows, k, d + 1)
    g = lambda: '.'.join(ss[j] for j in st[2:4])
    if t == 6: return 't%d' % ns[0]
    if t == 7: return 'List(%s)' % f(ks[0])
    if t == 8: return '(%s)' % ', '.join(map(f, ks))
    if t == 10: return '{%s}' % ', '.join('%s:%s' % (ss[a], f(k)) for a, k in zip(st, ks))
    if t == 11: return '%s(%s)' % (g(), ','.join(map(f, ks))) if ks else g()
    if t == 12:
        n = ns[1] if ns[0] >= 2 else 0
        mem = '{%s}' % ','.join(f(k) for k in ks[:n]) if n else ('{T}' if ns[0] == 0 else '{v}')
        return '(%s -%s-> %s)' % (','.join(map(f, ks[n:-1])), mem, f(ks[-1]))
    if t == 26: return 'lam:%s' % '/'.join(ss[j] for j in st)
    return 'm%d:%s' % (t, '.'.join(ss[j] for j in st))

def entries(proj):
    out = {}
    for f in glob.glob(proj + '/eco-stuff/**/*.ecuk', recursive=True):
        b = open(f, 'rb').read()
        kind = struct.unpack('<I', b[8:12])[0]; pay = b[112:]
        if kind == 1: out.setdefault('units', {})[b[48:80].decode()] = pay
        elif b'definitions 1' in pay[:16]: out['defs'] = pay
        else: out['state'] = pay
    return out

def state(pay):
    r = R(pay); ver = r.u(); entry = r.text()
    idx = r.lst(lambda: (r.text(), r.u()))
    return ver, entry, {h: section(r.raw(n)) for h, n in idx}

def defs(pay):
    r = R(pay); head = r.text(); ss = r.lst(r.text); rows = r.lst(r.row); mods = {}
    for _ in range(r.u()):
        home = '/'.join(ss[r.u()] for _ in range(3)); art = r.text()
        foreign = r.lst(lambda: '.'.join(ss[r.u()] for _ in range(4))); seen = r.h()
        def one():
            n = ss[r.u()]; i, s, t = r.h(), r.h(), r.h(); k = r.u()
            if k == 1: r.lst(lambda: (r.u(), r.u(), r.u(), r.lst(r.u), r.lst(r.u)))
            return n, i, s, t
        mods[home] = dict(artefact=art, foreign=foreign, seen=seen, defs={n: (i, s, t) for n, i, s, t in r.lst(one)})
    return head, mods

if __name__ == '__main__':
    v, e, secs = state(entries(sys.argv[1])['state'])
    print('version', v, 'entry', e)
    for h, s in secs.items():
        print('SECTION', h or '(accessors)', len(s['bytes']), 'bytes')
        for x in s['specs']:
            print('   ', x['name'], '::', x['type'], '' if x['body'] else '(no record)', x['body']['reads'] if x['body'] and x['body']['reads'] else '')
