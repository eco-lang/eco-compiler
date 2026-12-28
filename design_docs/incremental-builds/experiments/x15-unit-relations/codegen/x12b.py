import sys; sys.path.insert(0,'/tmp/rel/codegen'); sys.argv=['x','x']
from names import *
D='/tmp/ic/scale/dumps/'; b,e=h.frags(D+'base/out.mlir'),h.frags(D+'x12-e4/out.mlir'); ks=[k for k in e if b.get(k)!=e[k] and k[2]]
with ThreadPoolExecutor(4) as ex: ts=list(ex.map(lambda k:(funcs(text(b[k],'xb%d'%hash(k))) if k in b else [],funcs(text(e[k],'xe%d'%hash(k)))),ks))
A=N[1]; B=lambda f:re.sub(r'__eco_type_\d+_\d+','__eco_type_H',A(f)); C=lambda f:re.sub(r'shape = -?\d+ : i64','shape',B(f)); L=lambda f:re.sub(r'eco\.logical_(param|result)_types = \[[^\]]*\]','',C(f)); T=lambda f:re.sub(r'\}\) : \(\) -> \(\)?$|\) : \(\) -> \(\)?$|\s+$','',L(f).split('\n}) :')[0])
norm=lambda f:f
TR=lambda f:re.sub(r'\s*\}?\)? ?: \(\) -> \(\)?\)?\s*(\n\}\) : \(\) -> \(\)?)?$','',f)

for nm,fn in (('raw',TR),('symbol hash, across fragments',lambda f:TR(B(f))),('+logical',lambda f:TR(L(f)))):
    c=collections.Counter(fn(f) for x,_ in ts for f in x); left=[]
    for k,(_,y) in zip(ks,ts):
        for f in y:
            g=fn(f)
            if c[g]>0: c[g]-=1
            else: left.append((k,f))
    fs=[z for z in left if 'type_desc' not in z[1][:40]]; print(nm,'functions',len(fs),'descriptors',len(left)-len(fs),'units',len({z[0] for z in fs}))
print([re.sub(r'_\$_\d+','',re.search(r'sym_name = "([^"]+)"',f).group(1)) for _,f in fs][:40])
