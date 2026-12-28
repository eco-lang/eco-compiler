"""one.py BASE.mlir EDIT.mlir [-n] [unit-regex] [max]: text diffs of the functions that differ. -n blanks type hashes."""
import sys,re,collections,difflib
sys.path.insert(0,'/tmp/rel/codegen'); a=[x for x in sys.argv[1:] if x!='-n']; blank='-n' in sys.argv; sys.argv=['x','x']
from names import *
b,e=h.frags(a[0]),h.frags(a[1]); rx=a[2] if len(a)>2 else '.'; mx=int(a[3]) if len(a)>3 else 5; f=N[1] if blank else N[0]
nm=lambda t:(re.search(r'sym_name = "([^"]+)"',t) or re.search('(.*)',t)).group(1)
c=0
for k in e:
    if b.get(k)==e[k] or not re.search(rx,k[2] or str(k[0])): continue
    x=collections.defaultdict(list)
    for t in (funcs(text(b[k],'ob')) if k in b else []): x[N[1](nm(t))].append(t)
    xs={f(t) for v in x.values() for t in v}
    for t in funcs(text(e[k],'oe')):
        if f(t) in xs: continue
        c+=1
        if c>mx: sys.exit()
        o=(x[N[1](nm(t))] or [''])[0]; print('=====',k[2],k[1],nm(t))
        d=[l for l in difflib.unified_diff(f(o).split('\n'),f(t).split('\n'),lineterm='',n=0) if not l.startswith(('---','+++','@@'))]
        print('\n'.join(l[:230] for l in d[:10]))
