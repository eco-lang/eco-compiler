#!/usr/bin/env python3
"""ffuzz.py <eco> <from> <to>: xa-rebase's random programs, with definitions the front has to prepare across modules mixed in: aliases of
functions and kernels, point-free definitions with << and >>, partial applications, local functions with captures. POINTFREE=0 leaves them out
(then these are xa-rebase's programs). STEPS=1: one edit, from clean caches. STEPS=n: a chain with write-back, some edits undone.
CHECK=1: check mode. IMPORTS=1, MULTI=1 as in xa-rebase/fuzz.py. Env J."""
import sys,os,shutil,json
from concurrent.futures import ThreadPoolExecutor
a=sys.argv; D=os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0,D)
import runs
sys.argv=[a[0],a[1],'0',a[2],a[3]]
exec(open(D+'/../xa-rebase/fuzz.py').read().split("def build(")[0])
PF=os.environ.get('POINTFREE','1')=='1'; STEPS=int(os.environ.get('STEPS','1')); W=f"{D}/small/ff{os.environ.get('CHECK','')}{STEPS}{os.environ.get('IMPORTS','')}{int(PF)}"
class G2(Gen):
    def body(s,i):
        n,k,m=s.f[i]; r=s.r
        if not PF or r.random()<.45: return Gen.body(s,i)
        p=lambda k: s.pick(i,k,m); e=lambda v,d=1: s.int(i,m,d,v); I,P,T,H,L,Gg=(p(x) for x in 'IPTHLG'); o=[]
        if k=='I':
            o+=['abs','negate',f'(\\x -> {e(["x"])}) << (\\y -> {e(["y"])})','max 3',f'\\q -> {e(["q"])}', f'List.sum << List.map (\\x -> {e(["x"])}) << List.range 0','String.length << String.fromInt']
            if I: o+=[I,f'{I} << (\\x -> x + 1)',f'negate >> {I}',f'{I} >> {I}',f'let\n        go x =\n            {I} (x + 1)\n    in\n    go']
            if P: o+=[f'Tuple.first << {P} 2',f'{P} 3 >> Tuple.second']
            if H: o+=[f'{H} negate',f'{H} ({I})' if I else f'{H} abs',f'{H} (\\z -> z + 1) >> abs']
            if T: o+=[f'{T} ( 1, 2 )']
        if k=='P':
            o+=['Tuple.pair','\\x -> Tuple.pair (x + 1)','\\x y -> ( y, x )']
            if P: o+=[P,f'\\x -> {P} (x + 1)']
            if I: o+=[f'Tuple.pair << {I}']
        if k=='H':
            o+=['identity','(<<) negate','\\g -> g << g','\\g x -> List.foldl (\\y acc -> g (y + acc)) x [ x, 2 ]']
            if H: o+=[H,f'{H} << (\\g -> g >> abs)']
            if I: o+=[f'(>>) {I}',f'(<<) {I}']
        if k=='T':
            o+=['\\q -> max (Tuple.first q)']
            if T: o+=[T,f'{T} << Tuple.mapFirst negate']
            if P: o+=[f'\\q -> {P} (Tuple.first q) >> Tuple.first']
        if k=='L':
            o+=['List.reverse','List.map negate','List.filter (\\x -> x > 1) << List.map (\\x -> x * 2)','List.sort >> List.reverse','(::) 7']
            if L: o+=[L,f'{L} >> {L}']
            if I: o+=[f'List.map {I}',f'List.map ({I} << negate)']
        if k=='G':
            o+=['(::)','\\x -> List.reverse << (::) x']
            if Gg: o+=[Gg,f'\\x -> {Gg} x >> List.reverse']
        if k=='D': o+=['List.length','List.sort >> List.length','List.length << List.reverse']
        if k=='B':
            o+=['\\x -> T0.Box x << List.singleton','\\x y -> T0.Box y [ x ]']
        if k=='K' or not o: return Gen.body(s,i)
        return f'{n} =\n    '+r.choice(o)
def one(seed):
    g=G2(seed); n=len(g.f); bodies=[g.body(i) for i in range(n)]; calls=[]
    for i,(f,k,m) in enumerate(g.f):
        if g.r.random()<.5 or i>=n-3:
            r=f'M{m}.{f}'
            calls.append({'I':f'String.fromInt ({r} n)','P':f'String.fromInt (Tuple.first ({r} n 3))','T':f'String.fromInt ({r} ( n, 4 ) n)','H':f'String.fromInt ({r} (\\x -> x * n) n)','K':f'String.fromInt {r}','B':f'(case {r} n 2 of T0.Box a _ -> String.fromInt a)','L':f'String.fromInt (List.length ({r} [ n ]))','G':f'String.concat ({r} "a" [ "b" ])','D':f'String.fromInt ({r} [ n ])'}[k])
    d=f'{W}/{seed}'; shutil.rmtree(d,ignore_errors=True); g.write(d,bodies)
    imps='\n'.join(f'import M{m}' for m in range(g.nm))+'\nimport T0'
    def main(cs): open(d+'/src/A.elm','w').write(A%(imps,'\n    , '.join(cs)))
    main(calls); b0=runs.build(a[1],d,'base','base')
    if b0[0]: return seed,['BASE']
    shutil.copytree(d+'/eco-stuff',d+'/stuff0'); hist=[list(bodies)]; out=[]
    for st in range(STEPS):
        if g.r.random()<.3 and len(hist)>1: bodies=list(g.r.choice(hist))
        else:
            bodies=list(bodies)
            for i in g.r.sample(range(n),min(n,g.r.choice([1,1,2,4]) if os.environ.get('MULTI') else 1)):
                for _ in range(9):
                    b=g.body(i)
                    if b!=bodies[i]: break
                bodies[i]=b
        hist.append(bodies); g.write(d,bodies)
        if os.environ.get('MULTI'): main([c for c in calls if g.r.random()<.7] or calls)
        s=runs.build(a[1],d,f's{st}','wb' if STEPS>1 else 'on'); shutil.move(d+'/eco-stuff',d+'/warm'); shutil.copytree(d+'/stuff0',d+'/eco-stuff')
        f=runs.build(a[1],d,f'f{st}','full'); shutil.rmtree(d+'/eco-stuff'); shutil.move(d+'/warm',d+'/eco-stuff')
        if f[0]: return seed,out+['EDIT']
        out.append(runs.judge(s,f[1]))
        if 'DIFF' in out[-1] or 'CRASH' in out[-1]: break
    if all('DIFF' not in x and 'CRASH' not in x for x in out): shutil.rmtree(d)
    return seed,out
if __name__=='__main__':
    t={}
    with ThreadPoolExecutor(int(os.environ.get('J','4'))) as ex:
        for seed,o in ex.map(one,range(int(a[2]),int(a[3]))):
            for v in o: t[v]=t.get(v,0)+1
            if any(v!='same' for v in o): print(seed,o,flush=True)
    print('TOTAL',t)
