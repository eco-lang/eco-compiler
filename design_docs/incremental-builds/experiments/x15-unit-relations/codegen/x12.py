import sys; sys.path.insert(0,'/tmp/rel/codegen'); sys.argv=['x','x']
from names import *
D='/tmp/ic/scale/dumps/'; b,e=h.frags(D+'base/out.mlir'),h.frags(D+'x12-e4/out.mlir'); ks=[k for k in e if b.get(k)!=e[k] and k[2]]
with ThreadPoolExecutor(4) as ex: ts=list(ex.map(lambda k:(funcs(text(b[k],'xb%d'%hash(k))) if k in b else [],funcs(text(e[k],'xe%d'%hash(k)))),ks))
A=N[1]; B=lambda f:re.sub(r'__eco_type_\d+_\d+','__eco_type_H',A(f)); C=lambda f:re.sub(r'shape = -?\d+ : i64','shape',B(f)); L=lambda f:re.sub(r'eco\.logical_(param|result)_types = \[[^\]]*\]','',C(f)); T=lambda f:re.sub(r'\}\) : \(\) -> \(\)?$|\) : \(\) -> \(\)?$|\s+$','',L(f).split('\n}) :')[0])
norm=lambda f:f
TR=lambda f:re.sub(r'\s*\}?\)? ?: \(\) -> \(\)?\)?\s*(\n\}\) : \(\) -> \(\)?)?$','',f)
for nm,fn in (('raw',norm),('raw, tail trimmed',TR),('symbol hash',lambda f:TR(A(f))),('+type symbols',lambda f:TR(B(f))),('+shape',lambda f:TR(C(f))),('+logical',lambda f:TR(L(f)))):
    n=collections.Counter(); ex_=[]
    for k,(x,y) in zip(ks,ts):
        c=collections.Counter(map(fn,x))
        for f in y:
            g=fn(f)
            if c[g]>0: c[g]-=1
            else: n['desc' if k[2]=='typedesc' or 'type_desc' in f[:40] else 'func']+=1; ex_.append((k[2],k[1],f))
    print(nm,dict(n))
import random; random.seed(1); fs=[x for x in ex_ if 'type_desc' not in x[2][:40]]
print('units with remaining',len({x[:2] for x in fs})); 
for u,i,f in random.sample(fs,min(12,len(fs))): print(u,i,re.search(r'sym_name = "([^"]+)"',f).group(1), 'project.record' in f)
