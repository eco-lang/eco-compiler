"""names.py BASE.mlir EDIT.mlir... : for each fragment that differs, how many functions differ as text, and how many still
differ when (1) the type hash of every symbol, (2) also closure kinds, (3) also lambda / local ordinals, (4) also eco.logical_* and callee attrs' types are blanked."""
import re,subprocess,sys,os,collections,importlib.util
from concurrent.futures import ThreadPoolExecutor
s=importlib.util.spec_from_file_location('h','/tmp/rel/h.py'); h=importlib.util.module_from_spec(s); s.loader.exec_module(h)
T='/tmp/rel/codegen/out/tmp'; os.makedirs(T,exist_ok=True)
def text(b,i):
    p=f'{T}/{os.getpid()}-{i}.mlirbc'; open(p,'wb').write(b)
    r=subprocess.run(['timeout','60','/opt/llvm-mlir/bin/mlir-opt','--allow-unregistered-dialect','--mlir-print-op-generic',p],capture_output=True,text=True); os.remove(p); assert r.returncode==0,r.stderr[:300]; return r.stdout
def funcs(t):
    out=[]
    for f in re.split(r'\n(?=  "[\w.]+"\()',t)[1:]:
        n={}; out.append(re.sub(r'%(arg)?\d+',lambda x:n.setdefault(x.group(0),'%'+str(len(n))),f.rstrip().rstrip('})').rstrip()))
    return out
N=[lambda f:f, lambda f:re.sub(r'_\$_\d+',"_$_H",f)]
N.append(lambda f:re.sub(r'_closure_kind = -?\d+ : i64','_closure_kind',N[1](f)))
N.append(lambda f:re.sub(r'(_lambda_|_tail_\w+?\$|_lazy\d*\$?)\d+',r'\1N',N[2](f)))
N.append(lambda f:re.sub(r'eco\.logical_(param|result)_types = \[[^\]]*\]','',N[3](f)))
def go(bp,ep):
    b,e=h.frags(bp),h.frags(ep); ks=[k for k in e if b.get(k)!=e[k] and k[2]]
    with ThreadPoolExecutor(4) as ex: ts=list(ex.map(lambda k:(funcs(text(b[k],'b%s%d'%(re.sub(r'\W','_',k[2]),k[1]))) if k in b else [],funcs(text(e[k],'e%s%d'%(re.sub(r'\W','_',k[2]),k[1])))),ks))
    tot=sum(len(y) for _,y in ts); res=[]; still=[]
    for i,n in enumerate(N):
        d=0; u=0
        for k,(x,y) in zip(ks,ts):
            c=collections.Counter(map(n,x)); m=0
            for f in y:
                g=n(f)
                if c[g]>0: c[g]-=1
                else: m+=1
            d+=m; u+=m>0
        res.append((d,u))
    return len(ks),tot,res
for p in sys.argv[2:]:
    k,t,r=go(sys.argv[1],p); print(p.split('/')[-2],'units differ',k,'functions in them',t,'| functions(units) that differ: raw %s, no type hash %s, no closure kind %s, no ordinals %s, no logical types %s'%tuple(f'{a}({b})' for a,b in r),flush=True)
