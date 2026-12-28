"""grp.py SEED GROUPS SIZE ADDS JOBS: groups of real test modules in one program; add one more unrelated module; which units of the others change?"""
import sys,random,re; sys.path[:0]=['/tmp/rel/hunt']
import hunt; from hunt import *
T='/work/test/elm/src'; J='''{ "type": "application", "source-directories": [ "src" ], "elm-version": "0.19.1", "dependencies": { "direct": { "elm/core": "1.0.5", "elm/json": "1.1.3", "elm/bytes": "1.0.8", "elm/html": "1.0.0" }, "indirect": { "elm/virtual-dom": "1.0.3" } }, "test-dependencies": { "direct": {}, "indirect": {} } }'''
BAD=set(json.load(open(H+'/badmods.json')))
def pool():
    P={}
    for f,t in sorted((f,t) for t in [T]+[f'/work/test/{x}/src' for x in ('elm-core','elm-bugs','elm-json','elm-bytes','elm-conformance','elm-bug-fixes') if os.path.isdir(f'/work/test/{x}/src')] for f in os.listdir(t) if f.endswith('.elm')):
        s=open(f'{t}/{f}').read(); m=f[:-4]
        if m in BAD: continue
        if not f.endswith('.elm') or 'port module' in s or 'Platform' in s or 'Browser' in s or 'Debug.todo' in s: continue
        if not re.search(r'(?m)^main\b',s) or 'import Html exposing (text)' not in s: continue
        im=set(re.findall(r'(?m)^import ([\w.]+)',s))-{'Html','Dict','Set','Array','Bitwise','Char','Json.Decode','Json.Encode','Bytes','Bytes.Encode','Bytes.Decode','Tuple','String','List','Maybe','Basics'}
        if im: continue
        s=re.sub(r'\{-\|.*?-\}','',s,count=1,flags=re.S); P[m]=s
    return P
def prog(P,ms): 
    r={m:P[m] for m in ms}; r['AAaa']='module AAaa exposing (..)\n\n\naa : a -> a\naa x =\n    x\n'; r['Main']='module Main exposing (main)\n\nimport Html\nimport AAaa\n'+''.join(f'import {m}\n' for m in ms)+'\n\nmain =\n    Html.div []\n        [ '+'\n        , '.join(f'{m}.main' for m in ms)+'\n        ]\n'; return r
def go(d,mods,fresh=True):
    os.makedirs(d+'/src',exist_ok=True); open(d+'/elm.json','w').write(J); write(d,mods)
    if fresh: clear(d)
    return build(d,'o')
def main():
    seed,G,N,A,jobs=map(int,sys.argv[1:6]); P=pool(); names=sorted(P); rng=random.Random(seed); print(len(names),'modules in the pool',flush=True)
    L=open(H+f'/runs/g{seed}.jsonl','a')
    def grp(g):
        r=random.Random(seed*1000+g); ms=r.sample(names,N+A); base,add=ms[:N],ms[N:]; d=f'{H}/wk/grp{seed}-{g%jobs}'; rc,t=go(d+'/b',prog(P,base)); 
        if rc: print('group',g,'fails',t[-500:],flush=True); return
        fb=frags(d+'/b/o.mlir'); sb,_,_=rows(d+'/b/o.slices'); out0=run(d+'/b/o.mlir')
        for q in add:
            sync(d+'/b',d+'/w'); m=prog(P,base+[q]); rc,t=go(d+'/w',m,False)
            if rc: continue
            rk,_=go(d+'/k',m); wc=open(d+'/w/o.mlir','rb').read()==open(d+'/k/o.mlir','rb').read(); f=frags(d+'/k/o.mlir'); s,_,_=rows(d+'/k/o.slices')
            ch=[u for u in fb if f.get(u)!=fb[u] and 'author/project' in u and ':Main#' not in u]; pk=[u for u in fb if f.get(u)!=fb[u] and 'author' not in u]
            sl=[(x,s.get(x,('gone',))[0]) + (','.join(c for c in sb[x][2] if x in s and s[x][2][c]!=sb[x][2][c]),) for x in sb if (x not in s or s[x][1]!=sb[x][1]) and ':Main#' not in sb[x][0]]
            o=dict(g=g,add=q,wc=wc,changed=ch,pk=pk,slices=sl,group=base); ob=run(d+'/k/o.mlir'); la,lb=sorted(out0.split('\n')),sorted(ob.split('\n')); lost=[l for l in la if l not in lb]
            if lost: o['lost']=lost
            L.write(json.dumps(o)+'\n'); L.flush()
            if ch or not wc or lost: print(g,'+',q,'| changed:',ch,'| wc',wc,'| lost',[x[:150] for x in lost[:3]],'|',[x for x in sl if any(c.split(':')[1].split('#')[0].replace('.','_')==x[0].rsplit('_$_')[0].rsplit('_',1)[0] for c in ch)][:3],flush=True)
    with ThreadPoolExecutor(jobs) as ex: list(ex.map(grp,range(G)))
main()
