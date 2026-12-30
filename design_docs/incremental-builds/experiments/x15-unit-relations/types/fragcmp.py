"""fragcmp.py BASE.mlir EDIT.mlir : for every code fragment that differs, functions compared (1) as printed, (2) with the hashes inside names masked"""
import re, sys, subprocess, collections, tempfile, os
from concurrent.futures import ThreadPoolExecutor
sys.path.insert(0,'/tmp/rel'); from h import frags
def text(b):
    with tempfile.NamedTemporaryFile(suffix='.mlirbc',dir='/tmp/rel/types/runs') as f:
        f.write(b); f.flush()
        r=subprocess.run(['/opt/llvm-mlir/bin/mlir-opt','--allow-unregistered-dialect','--mlir-print-op-generic',f.name],capture_output=True,timeout=100)
    assert r.returncode==0, r.stderr[:500]
    return r.stdout.decode(errors='replace')
def funcs(t):
    out={}
    for f in re.split(r'\n(?=  "func\.func")',t)[1:]:
        m=re.search(r'sym_name = "([^"]+)"',f); f=re.split(r'\n(?=  "(?!func\.func))|\n(?=\}\))',f)[0]; body='"eco.' in f or 'func.return' in f
        n={}; out[m.group(1)]=re.sub(r'%(arg)?\d+(:\d+)?(#\d+)?',lambda x:n.setdefault(x.group(0).split('#')[0].split(':')[0],'%'+str(len(n)))+(x.group(3) or ''),f)
    return out
def mask(t):
    t=re.sub(r'_\$_\d+(_\d+)?','_$_H',t); return re.sub(r'__eco_type_[0-9a-f_]+','__eco_type_T',t)
def cmp(b,e):
    B,E=funcs(text(b)),funcs(text(e)); rest=[k for k in E if B.get(k)!=E[k]]
    C=collections.Counter(mask(v) for k,v in B.items() if E.get(k)!=v); no=[];re_=[]
    for k in rest:
        q=mask(E[k])
        if C[q]>0: C[q]-=1; no.append(k)
        else: re_.append(k)
    return len(E),len(no),re_
if __name__=='__main__':
    B,E=frags(sys.argv[1]),frags(sys.argv[2]); ks=[k for k in E if B.get(k)!=E[k] and k[2] and 'typedesc' not in k[2] and k in B]
    with ThreadPoolExecutor(6) as ex: rs=list(ex.map(lambda k:cmp(B[k],E[k]),ks))
    T=sum(r[0] for r in rs); N=sum(r[1] for r in rs); R=sum(len(r[2]) for r in rs)
    print(f'{len(ks)} fragments differ, holding {T} functions: unchanged {T-N-R}, only hashes in names {N}, really differ {R}; fragments with only name changes: {sum(1 for r in rs if not r[2])}')
    if len(sys.argv)>3:
        for k,r in zip(ks,rs): print('  ',k[2],k[1],'functions',r[0],'names only',r[1],'real:',', '.join(re.sub(r'_\$_\d+','',x) for x in r[2])[:300])
