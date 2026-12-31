#!/usr/bin/env python3
"""fuzz.py <eco> <bits,..> <from seed> <to seed>: random small programs, one function's body changed; skipping against full."""
import random,sys,os,json,shutil,subprocess,re
from concurrent.futures import ThreadPoolExecutor
T='/tmp/claude-1000/s/122492253417/scratchpad/inv/xa-rebase'; K='/work/local-dev/incremental-dev'
eco=sys.argv[1]; bits=[int(b) for b in sys.argv[2].split(',')]; lo,hi=int(sys.argv[3]),int(sys.argv[4])
env=dict(os.environ,ECO_HOME=T+'/smallhome'); W=T+'/small/fuzz'+os.environ.get('IMPORTS','')
ELM=open('/work/test/relations/hashed-lost/elm.json').read()
A=open(T+'/small/gen.py').read().split("A='''")[1].split("'''")[0].replace('\\\\','\\')
SIG={'I':'Int -> Int','P':'Int -> Int -> ( Int, Int )','T':'( Int, Int ) -> Int -> Int','H':'(Int -> Int) -> Int -> Int','K':'Int','B':'Int -> Int -> T0.Box','L':'List Int -> List Int','G':'a -> List a -> List a','D':'List comparable -> Int'}
class Gen:
    def __init__(s,seed):
        s.r=random.Random(seed); s.nm=s.r.randint(3,7); s.f=[]
        for i in range(s.r.randint(6,16)): s.f.append((f'f{i}',s.r.choice('IIPPTTHHKBLGDI'),s.r.randrange(s.nm)))
        s.f.sort(key=lambda x:(x[2],int(x[0][1:])))
    def callees(s,i,k): return [f for f in s.f[:i] if f[1]==k]
    def ref(s,f,m): return f[0] if f[2]==m else f'M{f[2]}.{f[0]}'
    def pick(s,i,k,m):
        c=s.callees(i,k); return s.ref(s.r.choice(c),m) if c else None
    def int(s,i,m,d,v):
        t=s.int0(i,m,d,v); return t if ' ' not in t else f'({t})'
    def int0(s,i,m,d,v):
        r=s.r
        for _ in range(30):
            c=r.randrange(17)
            if d<=0 or c==0: return r.choice(v+[str(r.randint(1,9))])
            e=lambda: s.int(i,m,d-1,v)
            if c==1: return f'({e()} {r.choice("+-*")} {e()})'
            if c==2: return f'String.length (String.repeat (modBy 5 {e()}) "{r.choice("abc")}")'
            if c in(3,4):
                g=s.pick(i,'I',m)
                if g: return f'{g} ({e()})'
            if c in(5,6):
                g=s.pick(i,'P',m)
                if g: return f'case {g} ({e()}) ({e()}) of ( a{d}, b{d} ) -> a{d} * 2 - b{d}'
            if c in(7,8):
                g=s.pick(i,'T',m)
                if g: return f'{g} ( {e()}, {e()} ) ({e()})'
            if c in(9,10):
                g=s.pick(i,'H',m)
                if g:
                    h=s.pick(i,'I',m)
                    fn=h if h and r.random()<.4 else f'(\\z{d} -> {s.int(i,m,d-1,v+[f"z{d}"])})'
                    return f'{g} {fn} ({e()})'
            if c==11:
                g=s.pick(i,'K',m)
                if g: return g
            if c==12:
                g=s.pick(i,'B',m)
                if g: return f'(case {g} ({e()}) ({e()}) of T0.Box p{d} q{d} -> p{d} + List.length q{d})'
            if c==13:
                g=s.pick(i,'L',m)
                if g: return f'List.sum ({g} [ {e()}, {e()} ])'
            if c==14:
                g=s.pick(i,'G',m)
                if g: return r.choice([f'List.length ({g} "q" [ "r", String.fromInt ({e()}) ])',f'List.sum ({g} ({e()}) [ 3, 4 ])',f'List.length ({g} ( 1, {e()} ) [])'])
            if c==15:
                g=s.pick(i,'D',m)
                if g: return r.choice([f'{g} [ {e()}, 2 ]',f'{g} [ "k", String.fromInt ({e()}) ]',f'{g} [ \'c\' ]'])
            if c==16: return f'List.{r.choice(["sum (List.map","length (List.filter (always True) << List.map"][:1])} (\\w{d} -> {s.int(i,m,d-1,v+[f"w{d}"])}) (List.range 0 (modBy 4 ({e()}))))' 
        return '1'
    def body(s,i):
        n,k,m=s.f[i]; r=s.r; e=lambda v=['n'],d=2: s.int(i,m,d,v)
        rec=r.random()<.65
        if k=='K': return f'{n} =\n    '+(str(r.randint(1,5000)) if r.random()<.5 else s.pick(i,'K',m) or e([]))
        if k=='I':
            return f'{n} n =\n    '+(f'if n <= {r.randint(0,3)} then\n        {e()}\n\n    else\n        {n} (n - {r.randint(1,3)}) + {e()}' if rec else e())
        if k=='P':
            v=['n','m']
            def leaf():
                c=r.random(); g=s.pick(i,'P',m)
                if c<.45 and g: return f'{g} ({e(v)}) ({e(v,1)})'
                if c<.6: return f'List.foldl (\\i{r.randint(0,99)} acc -> acc) ( n, m ) (List.range 0 (modBy 3 m))'
                return f'( {e(v)}, {e(v,1)} )'
            return f'{n} n m =\n    if n <= {r.randint(0,3)} then\n        {leaf()}\n\n    else if modBy 3 m == 1 then\n        {leaf()}\n\n    else\n        '+(f'{n} (n - 1) ({e(v,1)})' if rec else leaf())
        if k=='T':
            g=s.pick(i,'T',m); v=['n','a','b']
            use=r.choice(['Tuple.first p',f'{g} p (n + 1)' if g else 'Tuple.second p','List.length [ p, p ]' if r.random()<.5 else 'Tuple.second p'])
            return f'{n} p n =\n    if n <= {r.randint(0,3)} then\n        {use}\n\n    else\n        case p of\n            ( a, b ) ->\n                '+(f'{n} p (n - 1) + {e(v)}' if rec else e(v))
        if k=='H':
            return f'{n} f n =\n    '+(f'if n <= {r.randint(0,2)} then\n        f n\n\n    else\n        {n} f (n - 1) {r.choice("+-")} f ({e()})' if rec else f'f ({e()}) + {e()}')
        if k=='B':
            v=['n','m']; g=s.pick(i,'B',m)
            return f'{n} n m =\n    if n > 100 then\n        {n} (n - 7) m\n\n    else if m > 5 then\n        '+(f'{g} m ({e(v,1)})' if g and r.random()<.5 else f'T0.Box ({e(v)}) [ m ]')+f'\n\n    else\n        T0.Box ({e(v,1)}) [ n, {e(v,1)} ]'
        if k=='L': return f'{n} xs =\n    List.{r.choice(["map","filterMap (Just <<"])} '.replace('filterMap (Just <<','map (')+(lambda x: f'(\\x -> {x})')(e(['x']))+' (List.reverse xs)' if False else f'{n} xs =\n    List.map (\\x -> {e(["x"])}) (List.reverse xs)'
        if k=='G': return f'{n} a xs =\n    '+r.choice(['a :: xs','List.reverse (a :: xs)','List.concatMap (\\x -> [ x, a ]) xs','case xs of\n        [] ->\n            [ a ]\n\n        y :: ys ->\n            y :: '+n+' a ys'])
        if k=='D': return f'{n} xs =\n    '+r.choice(['Dict.foldl (\\_ v acc -> acc * 3 + v) 0 (Dict.fromList (List.indexedMap (\\i x -> ( x, i )) xs))','Dict.size (Dict.fromList (List.map (\\x -> ( x, 1 )) xs))','List.length (List.sort xs)','Dict.foldl (\\_ v acc -> acc * 5 + v) 1 (Dict.fromList (List.indexedMap (\\i x -> ( x, i )) xs))'])
    def write(s,d,bodies):
        os.makedirs(d+'/src',exist_ok=True); open(d+'/elm.json','w').write(ELM)
        open(d+'/src/T0.elm','w').write('module T0 exposing (..)\n\n\ntype Box\n    = Box Int (List Int)\n')
        for m in range(s.nm):
            txt='\n'.join(bodies[i] for i,x in enumerate(s.f) if x[2]==m); t=f'module M{m} exposing (..)\n\nimport Dict\nimport T0\n'+''.join(f'import M{j}\n' for j in range(m) if not os.environ.get('IMPORTS') or f'M{j}.' in txt)+'\n\nunused : Int\nunused =\n    0\n'
            for i,(n,k,mm) in enumerate(s.f):
                if mm==m: t+=f'\n\n{n} : {SIG[k]}\n{bodies[i]}\n'
            open(f'{d}/src/M{m}.elm','w').write(t)
def build(d,out,pm):
    json.dump({"incremental":True,"test":{"pm":pm,"loopSample":1 if pm else 0,"load":int(os.environ.get("LOAD","4")) if pm else 0},"names":{"slicesDump":f'{d}/{out}.tsv'}},open(f'{d}/{out}.json','w'))
    r=subprocess.run([eco,'make','src/A.elm','--optimize','--stats','--config',out+'.json','--local-package','eco/kernel=/work/eco-kernel','--local-package','eco/system=/work/system-kernel','--local-package','eco/experimental=/work/experimental-kernel','--output='+out+'.mlir'],cwd=d,env=env,capture_output=True,text=True)
    open(f'{d}/{out}.log','w').write(r.stdout+r.stderr)
    return r.returncode,(open(f'{d}/{out}.mlir','rb').read() if os.path.exists(f'{d}/{out}.mlir') else b''),r.stdout+r.stderr
def one(seed):
    g=Gen(seed); n=len(g.f); bodies=[g.body(i) for i in range(n)]
    calls=[]
    for i,(f,k,m) in enumerate(g.f):
        if g.r.random()<.5 or i>=n-3:
            r=f'M{m}.{f}'
            calls.append({'I':f'String.fromInt ({r} n)','P':f'String.fromInt (Tuple.first ({r} n 3))','T':f'String.fromInt ({r} ( n, 4 ) n)','H':f'String.fromInt ({r} (\\x -> x * n) n)','K':f'String.fromInt {r}','B':f'(case {r} n 2 of T0.Box a _ -> String.fromInt a)','L':f'String.fromInt (List.length ({r} [ n ]))','G':f'String.concat ({r} "a" [ "b" ])','D':f'String.fromInt ({r} [ n ])'}[k])
    d=f'{W}/{seed}'; shutil.rmtree(d,ignore_errors=True); g.write(d,bodies)
    imps='\n'.join(f'import M{m}' for m in range(g.nm))+'\nimport T0'
    open(d+'/src/A.elm','w').write(A%(imps,'\n    , '.join(calls)))
    rc,b0,log=build(d,'base',24)
    if rc: return seed,'BASE',log[log.find('--'):][:400]
    shutil.move(d+'/eco-stuff',d+'/stuff0')
    i=g.r.randrange(n)
    for _ in range(9):
        b=g.body(i)
        if b!=bodies[i]: break
    bodies[i]=b; g.write(d,bodies)
    res={}
    for b in [0]+bits:
        shutil.rmtree(d+'/eco-stuff',ignore_errors=True); shutil.copytree(d+'/stuff0',d+'/eco-stuff'); res[b]=build(d,f'b{b}',b)
    if res[0][0]: return seed,'EDIT',res[0][2][-300:]
    out={}
    for b in bits: out[b]='CRASH' if res[b][0] else 'gaveup' if 'gave up' in res[b][2] or 'no stored facts' in res[b][2] else 'NOSKIP' if b&4 and 'PM skip-round' not in res[b][2] else 'same' if res[b][1]==res[0][1] else 'DIFF'
    if all(v=='same' for v in out.values()): shutil.rmtree(d)
    return seed,g.f[i],out
if __name__=='__main__':
    tally={}
    with ThreadPoolExecutor(int(os.environ.get('J','4'))) as ex:
        for seed,k,o in ex.map(one,range(lo,hi)):
            key=o if isinstance(o,dict) else {'x':k}
            for b,v in key.items(): tally[(b,v)]=tally.get((b,v),0)+1
            if not isinstance(o,dict) or any(v!='same' for v in o.values()): print(seed,k,o,flush=True)
    print(tally)
