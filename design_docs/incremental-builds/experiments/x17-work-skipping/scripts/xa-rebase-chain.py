#!/usr/bin/env python3
"""chain.py <eco> <from> <to>: random small programs, a chain of edits (some undone), each build skipping and writing its
facts back (pm 196), against a full build of the same source from the clean caches. Env J, STEPS."""
import sys,os
a=sys.argv; sys.argv=[a[0],a[1],'196',a[2],a[3]]
exec(open(os.path.dirname(os.path.abspath(__file__))+'/fuzz.py').read().split("if __name__=='__main__'")[0])
W=T+'/small/chain'+os.environ.get('IMPORTS','')
def chain(seed):
    g=Gen(seed); n=len(g.f); bodies=[g.body(i) for i in range(n)]; calls=[]
    for i,(f,k,m) in enumerate(g.f):
        if g.r.random()<.5 or i>=n-3:
            r=f'M{m}.{f}'
            calls.append({'I':f'String.fromInt ({r} n)','P':f'String.fromInt (Tuple.first ({r} n 3))','T':f'String.fromInt ({r} ( n, 4 ) n)','H':f'String.fromInt ({r} (\\x -> x * n) n)','K':f'String.fromInt {r}','B':f'(case {r} n 2 of T0.Box a _ -> String.fromInt a)','L':f'String.fromInt (List.length ({r} [ n ]))','G':f'String.concat ({r} "a" [ "b" ])','D':f'String.fromInt ({r} [ n ])'}[k])
    d=f'{W}/{seed}'; shutil.rmtree(d,ignore_errors=True); g.write(d,bodies)
    imps='\n'.join(f'import M{m}' for m in range(g.nm))+'\nimport T0'
    open(d+'/src/A.elm','w').write(A%(imps,'\n    , '.join(calls)))
    rc,b0,log=build(d,'base',24)
    if rc: return seed,['BASE']
    shutil.copytree(d+'/eco-stuff',d+'/stuff0'); hist=[list(bodies)]; out=[]
    for st in range(int(os.environ.get('STEPS','6'))):
        if g.r.random()<.3 and len(hist)>1: bodies=list(g.r.choice(hist))
        else:
            bodies=list(bodies)
            for i in g.r.sample(range(n),min(n,g.r.choice([1,1,2,4]) if os.environ.get('MULTI') else 1)): bodies[i]=g.body(i)
        hist.append(bodies); g.write(d,bodies)
        if os.environ.get('MULTI'):
            use=[c for c in calls if g.r.random()<.7] or calls; open(d+'/src/A.elm','w').write(A%(imps,'\n    , '.join(use)))
        s=build(d,f's{st}',196); shutil.move(d+'/eco-stuff',d+'/warm'); shutil.copytree(d+'/stuff0',d+'/eco-stuff'); f=build(d,f'f{st}',0); shutil.rmtree(d+'/eco-stuff'); shutil.move(d+'/warm',d+'/eco-stuff')
        if f[0]: return seed,out+['EDIT']
        out.append('CRASH' if s[0] else 'nofacts' if 'no stored facts' in s[2] else 'gaveup' if 'gave up' in s[2] else 'NOSKIP' if 'PM skip-round' not in s[2] else 'same' if s[1]==f[1] else 'DIFF')
        if out[-1] in('DIFF','CRASH'): break
    if all(o=='same' for o in out): shutil.rmtree(d)
    return seed,out
t={}
with ThreadPoolExecutor(int(os.environ.get('J','4'))) as ex:
    for seed,o in ex.map(chain,range(lo,hi)):
        for v in o: t[v]=t.get(v,0)+1
        if any(v!='same' for v in o): print(seed,o,flush=True)
print(t)
