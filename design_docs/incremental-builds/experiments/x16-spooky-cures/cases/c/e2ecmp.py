"""e2ecmp.py NAME: the 764 test programs' generated code, functions and kinds of calls, NAME against the unchanged compiler"""
import sys,re,os,collections
sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; from iso import *
n=sys.argv[1]; R='/tmp/fix/e2e'; tot=collections.Counter(); ex=[]
mask=lambda s:re.sub(r'_\$_\d+(_\d+)?','_$_H',re.sub(r'loc\(.*?\)','',s))
def fs(p): F=frags(p); return load(F,[k for k in F if code(k)])
for d in sorted(os.listdir(R+'/cur')):
    a,b=f'{R}/cur/{d}/o.mlir',f'{R}/{n}/{d}/o.mlir'
    if not(os.path.exists(a) and os.path.exists(b)): continue
    tot['programs']+=1
    if open(a,'rb').read()==open(b,'rb').read(): continue
    tot['differ']+=1
    try: A,B=fs(a),fs(b)
    except Exception as e: tot['unreadable '+repr(e)[:60]]+=1; continue
    tot['functions cur']+=len(A); tot['functions new']+=len(B); tot['text cur']+=sum(map(len,A.values())); tot['text new']+=sum(map(len,B.values()))
    ca,cb=[collections.Counter(map(mask,x.values())) for x in (A,B)]
    kinds=lambda X:collections.Counter(re.findall(r'_call_kind = "\w+"|_stage_hint|"eco\.papCreate"|"eco\.papExtend"|"eco\.call"',''.join(X.values())))
    ka,kb=kinds(A),kinds(B)
    for k in set(ka)|set(kb):
        if ka[k]!=kb[k]: tot[f'{k}: change in total']+=kb[k]-ka[k]
    new=cb-ca; new={v for v in new if v not in ca}
    if new:
        tot['programs with a function body not seen before']+=1; tot['such functions']+=len(new); ex.append((d,[k for k,v in B.items() if mask(v) in new][:4]))
for k,v in sorted(tot.items()): print(v,k)
for e in ex[:12]: print(str(e)[:300])
