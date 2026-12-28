"""chan.py SCENARIO... : channels which one random edit in one program can not show"""
import sys,os,json,random,shutil,time,hashlib
sys.path.insert(0,'/tmp/rel/hunt'); import hunt,gen,mkzoo
from hunt import *
W=H+'/wk/'+os.environ.get('CH','chan')
RD=lambda p:open(p+'/o.mlir','rb').read()
def base(tag='base',mods=None,flags=None,cfg=None):
    p=f'{W}/{tag}'; mods=mods or dict(mkzoo.M); write(p,mods); clear(p); r,t=build(p,'o',flags,cfg); assert r==0,t[:3000]; return p,mods
def clean(tag,mods,flags=None,cfg=None):
    p=f'{W}/{tag}'; write(p,mods); clear(p); r,t=build(p,'o',flags,cfg); return p,r,t
def ngen(p): return [u for u,s in rows(p+'/o.slices')[1].items() if s!='hit']
def comp(a,b):
    fa,fb=frags(a+'/o.mlir'),frags(b+'/o.mlir'); return [u for u in {**fa,**fb} if fa.get(u)!=fb.get(u)]
def edits(n,seed,mods,ops=None):
    rng=random.Random(seed); names=ops or list(gen.OPS); out=[]
    while len(out)<n:
        nm=rng.choice(names); r=gen.OPS[nm](rng,mods)
        if r and r[0]!=mods: out.append((nm,r[1],r[0]))
    return out
def aba(n=40):
    b,m=base(); A=RD(b); w=W+'/w'; bad=0; g=C2=0
    for nm,d,e in edits(n,11,m):
        sync(b,w); write(w,e); r,t=build(w,'o')
        rows1=ngen(w) if r==0 else None; write(w,m); r2,t2=build(w,'o'); same=RD(w)==A; u=ngen(w)
        if not same or u: print('ABA',nm,d,'| B rc',r,'| back == A',same,'| units generated on return',u[:6],len(u))
        bad+=not same
    print('aba done',n,'bad',bad)
def chain(n=60,seed=21,direct=False,flags=None):
    m=mkzoo.direct() if direct else dict(mkzoo.M); b,_=base('chain',m,flags); rng=random.Random(seed); bad=0; ok=0; hist=[]
    out=run(b+'/o.mlir')
    while ok<n:
        nm=rng.choice(list(gen.OPS)); 
        try: r=gen.OPS[nm](rng,m)
        except Exception as x: continue
        if not r or r[0]==m: continue
        write(b,r[0]); rc,t=build(b,'o',flags); k,rk,tk=clean('chainclean',r[0],flags); hist.append((nm,r[1],rc))
        if (rc==0)!=(rk==0): print('CHAIN exit codes',nm,r[1],rc,rk); save('chain-%d-%d'%(seed,ok),m,r[0],hist)
        if rk: continue
        ok+=1
        if RD(b)!=RD(k):
            bad+=1; print('CHAIN warm != clean at',ok,nm,r[1],comp(b,k)); save('chain-%d-%d'%(seed,ok),m,r[0],hist); print(hist[-4:]); clear(b); build(b,'o',flags)
        o2=run(k+'/o.mlir')
        if o2!=out:
            e=elm(W+'/e',r[0])
            if e!=o2: print('CHAIN differs from Elm',ok,nm,r[1]); save('chainelm-%d-%d'%(seed,ok),m,r[0],hist)
        out=o2; m=r[0]
    print('chain done',n,'bad',bad,'tries',len(hist))
def save(n,b,e,h=None):
    p=f'{H}/keep/{n}'; os.makedirs(p,exist_ok=True); json.dump(dict(base=b,edit=e,hist=h),open(p+'/mods.json','w'))
CFG={'inlinepost':{'inline':{'postMonoThreshold':25}},'inlinepre':{'inline':{'preMonoThreshold':30}},'eta':{'inline':{'etaThreshold':40}},'hoist':{'cafMemo':{'hoist':{'enabled':False}}},'cafoff':{'cafMemo':{'enabled':False}},'lssoff':{'lss':{'enabled':False}},'lss2':{'lss':{'maxSetSize':2}},'taggedoff':{'repr':{'taggedUnions':False}},'nullable':{'repr':{'nullableMaybe':False}},'erase':{'repr':{'eraseWrappers':False}},'cse':{'cse':{'enabled':False}},'borrow':{'borrow':False}}
def configs():
    b,m=base()
    import re as R
    for n,c in CFG.items():
        w=W+'/w'; sync(b,w); r,t=build(w,'o',None,c)
        if r: print('config',n,'rejected:',t.strip()[-200:]); continue
        k,rk,tk=clean('k',m,None,c); s=RD(w)==RD(k); u=ngen(w); mt=ecot(b); mw=ecot(w); print('config',n,'warm==clean',s,'output==base',RD(w)==RD(b),'units generated',len(u),'modules compiled',sum(mt.get(q)!=mw[q] for q in mw))
        build(w,'o'); print('     back to default: ==base',RD(w)==RD(b),'units generated',len(ngen(w)))
def flags():
    b,m=base(); w=W+'/w'; sync(b,w)
    d=dict(m); d['Main']=d['Main'].replace('Debug.log "R" (render n)','render n').replace('Debug.log "D" r','r')
    for fl in ([],['--optimize','--debug'],['--debug'],['--optimize','--debug']):
        r,t=build(w,'o',fl); k,rk,_=clean('k',m,fl); print('flags',fl,'rc',r,rk,'warm==clean',RD(w)==RD(k),'units generated',len(ngen(w)))
    write(w,d)
    for fl in (['--optimize','--debug'],['--optimize'],[],['--optimize']):
        r,t=build(w,'o',fl); k,rk,_=clean('k',d,fl); print('no Debug, flags',fl,'rc',r,rk,'warm==clean',RD(w)==RD(k),'units generated',len(ngen(w)))
def deps():
    b,m=base(); w=W+'/w'; J=open(H+'/zoo/elm.json').read()
    V={'json 1.1.3':J.replace('"elm/json": "1.1.4"','"elm/json": "1.1.3"'),'add random+time':J.replace('"elm/parser": "1.1.0"','"elm/parser": "1.1.0", "elm/random": "1.0.0", "elm/time": "1.0.0"'),'reformat':J.replace('    ','  '),'order':J.replace('"elm/json": "1.1.4", "elm/bytes": "1.0.8"','"elm/bytes": "1.0.8", "elm/json": "1.1.4"'),'indirect time':J.replace('"indirect": {}\n    },\n    "test','"indirect": { "elm/time": "1.0.0" }\n    },\n    "test')}
    for n,j in V.items():
        sync(b,w); open(w+'/elm.json','w').write(j); r,t=build(w,'o'); k=W+'/k'; write(k,m); clear(k); open(k+'/elm.json','w').write(j); rk,_=build(k,'o'); mt=ecot(b); mw=ecot(w)
        print('deps',n,'rc',r,rk,'warm==clean',r==0 and RD(w)==RD(k),'==base',r==0 and RD(w)==RD(b),'units',ngen(w)[:9] if r==0 else t[-300:],'modules',sum(mt.get(q)!=mw[q] for q in mw)); open(w+'/elm.json','w').write(J); r,_=build(w,'o'); print('    back ==base',RD(w)==RD(b),'units',len(ngen(w))); open(k+'/elm.json','w').write(J)
def mtimes():
    b,m=base(); w=W+'/w'
    e=dict(m); e['Consts']=e['Consts'].replace('    12','    13')
    for n in ('same mtime, same size','mtime 1 h older','mtime 1 h newer','touch only','older after a build of the edit'):
        sync(b,w); p=w+'/src/Consts.elm'; st=os.stat(p); x=m if n=='touch only' else e
        open(p,'w').write(x['Consts']); ns={'same mtime, same size':st.st_mtime_ns,'mtime 1 h older':st.st_mtime_ns-3600*10**9,'mtime 1 h newer':st.st_mtime_ns+3600*10**9,'touch only':st.st_mtime_ns+5*10**9,'older after a build of the edit':st.st_mtime_ns+10**9}[n]; os.utime(p,ns=(ns,ns)); r,t=build(w,'o')
        if n.startswith('older after'): open(p,'w').write(m['Consts']); os.utime(p,ns=(st.st_mtime_ns-10**12,)*2); r,t=build(w,'o'); x=m
        k,rk,_=clean('k',x); print('mtime:',n,'| warm==clean',RD(w)==RD(k),'units',ngen(w))
def paths():
    b,m=base(); w=W+'/deep/er/dir name/w'; sync(b,w); r,t=build(w,'o'); print('moved project (warm): ==base',RD(w)==RD(b),'units',len(ngen(w)))
    p=W+'/two'; write(p,m); clear(p); os.makedirs(p+'/lib/Sub',exist_ok=True)
    for x in ('Tree','NumGen'): os.replace(f'{p}/src/{x}.elm',f'{p}/lib/{x}.elm')
    J=open(p+'/elm.json').read(); open(p+'/elm.json','w').write(J.replace('[ "src" ]','[ "src", "lib" ]')); r,t=build(p,'o'); print('two source dirs, clean: rc',r,'==base',RD(p)==RD(b)); open(p+'/elm.json','w').write(J.replace('[ "src" ]','[ "lib", "src" ]')); r,t=build(p,'o'); print('   order swapped, warm: rc',r,'==base',RD(p)==RD(b),'units',len(ngen(p)))
    sync(b,w:=W+'/w'); os.makedirs(w+'/lib',exist_ok=True); os.replace(w+'/src/Tree.elm',w+'/lib/Tree.elm'); open(w+'/elm.json','w').write(J.replace('[ "src" ]','[ "src", "lib" ]')); r,t=build(w,'o'); mt=ecot(b); mw=ecot(w); print('module file moved to another source dir, warm: ==base',RD(w)==RD(b),'units',len(ngen(w)),'modules',[q for q in mw if mt.get(q)!=mw[q]])
    for q in ('elm.json',): open(p+'/'+q,'w').write(J); open(w+'/'+q,'w').write(J)
    x=dict(m); x['Lonely']='module Lonely exposing (..)\n\n\nx : number\nx =\n    1\n'; sync(b,w); write(w,x); r,t=build(w,'o'); print('file that nobody imports, warm: ==base',RD(w)==RD(b),'units',len(ngen(w)))
def det(n=12):
    b,m=base(); A=RD(b); from concurrent.futures import ThreadPoolExecutor as T
    def f(i):
        s=0
        for j in range(n//4): k,_,_=clean(f'det{i}',m); s+=RD(k)==A
        return s
    print('clean builds identical to the first:',sum(T(4).map(f,range(4))),'of',n//4*4)
def damage(n=30):
    b,m=base(); w=W+'/w'; rng=random.Random(5); E=edits(n,77,m)
    for i in range(n):
        sync(b,w); fs=[os.path.join(d,f) for d,_,x in os.walk(w+'/eco-stuff') for f in x if not f.endswith('d.dat')]; k=rng.sample(fs,rng.choice([1,3,20,len(fs)//2]))
        for f in k: os.remove(f)
        write(w,E[i][2]); r,t=build(w,'o'); kk,rk,tk=clean('k',E[i][2])
        if (r==0)!=(rk==0) or (r==0 and RD(w)!=RD(kk)): print('DAMAGE',len(k),'files removed',E[i][1],r,rk,t[-400:],[os.path.basename(f) for f in k][:5])
    print('damage done',n)
def entries():
    b,m=base(); w=W+'/w'; m2=dict(m); m2['Other']=m['Main'].replace('module Main','module Other').replace('    [ ( "ShapeUse", ShapeUse.results )\n    , ','    [ '); sync(b,w); write(w,m2)
    def bo(p,entry):
        c=f'{p}/x.cfg.json'; json.dump({'names':{'slicesDump':p+'/o.slices'}},open(c,'w')); r=subprocess.run([ECO,'make',*FLAGS,'--config',c,f'--output={p}/o.mlir',f'src/{entry}.elm'],cwd=p,env=ENV,capture_output=True,timeout=100); return r.returncode,(r.stdout+r.stderr).decode(errors='replace')
    r,t=bo(w,'Other'); k=W+'/k'; write(k,m2); clear(k); r2,_=bo(k,'Other'); print('other entry after Main: rc',r,'warm==clean',RD(w)==RD(k),'units generated',len(ngen(w)))
    r,t=bo(w,'Main'); print('back to Main: ==base',RD(w)==RD(b),'units generated',len(ngen(w))); 
    r=subprocess.run([ECO,'make',*FLAGS,f'--output={w}/two.mlir','src/Main.elm','src/Other.elm'],cwd=w,env=ENV,capture_output=True,timeout=100); print('two entries at once: rc',r.returncode,(r.stdout+r.stderr).decode(errors='replace')[:600])
def kill(n=20):
    import signal
    b,m=base(); w=W+'/w'; rng=random.Random(9); E=edits(n,99,m); bad=0; hit=0
    for nm,d,e in E:
        sync(b,w); write(w,e); c=f'{w}/o.cfg.json'; json.dump({'names':{'slicesDump':w+'/o.slices'}},open(c,'w'))
        p=subprocess.Popen([ECO,'make',*FLAGS,'--config',c,f'--output={w}/o.mlir','src/Main.elm'],cwd=w,env=ENV,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL); time.sleep(rng.uniform(.1,.6)); 
        if p.poll() is None: hit+=1; p.kill()
        p.wait(); r,t=build(w,'o'); k,rk,_=clean('k',e)
        if (r==0)!=(rk==0) or (r==0 and RD(w)!=RD(k)): bad+=1; print('KILL',d,r,rk)
    print('kill done',n,'killed while running',hit,'bad',bad)
def entrypath():
    b,m=base(); w=W+'/w'
    for n,e,o in (('./src','./src/Main.elm','o.mlir'),('absolute',W+'/w/src/Main.elm','o.mlir'),('other output name','src/Main.elm','sub.mlir')):
        sync(b,w); c=f'{w}/o.cfg.json'; json.dump({'names':{'slicesDump':w+'/o.slices'}},open(c,'w')); r=subprocess.run([ECO,'make',*FLAGS,'--config',c,f'--output={w}/{o}',e],cwd=w,env=ENV,capture_output=True,timeout=100); print('entry',n,'rc',r.returncode,'==base',open(f'{w}/{o}','rb').read()==RD(b),'units',len(ngen(w)))
def readd():
    b,m=base(); w=W+'/w'; sync(b,w); st=os.stat(w+'/src/Bag.elm').st_mtime_ns
    e=dict(m); e['Zz']=e.pop('Bag').replace('module Bag','module Zz'); e['BagUse']=re.sub(r'\bBag\b','Zz',e['BagUse']); write(w,e); r,t=build(w,'o'); k,_,_=clean('k',e); print('module renamed: warm==clean',r==0 and RD(w)==RD(k),t[-200:] if r else '','stale artefact kept:',any('Bag.ecot' in f for _,_,x in os.walk(w) for f in x if f=='Bag.ecot'))
    f=dict(m); f['Bag']=f['Bag'].replace('empty : Bag k','unusedNew : Int\nunusedNew =\n    1\n\n\nempty : Bag k').replace('Maybe.withDefault 0 m + 1','Maybe.withDefault 0 m + 2'); write(w,f); os.utime(w+'/src/Bag.elm',ns=(st,st)); r,t=build(w,'o'); k,_,_=clean('k',f); print('another module under the old name with the old mtime: warm==clean',RD(w)==RD(k))
def configs2():
    b,m=base(); w=W+'/w'
    for n,c in {'mono.lss off':{'mono':{'lss':{'enabled':False}}},'mono.lss maxSetSize 2':{'mono':{'lss':{'maxSetSize':2}}},'mono.cse off':{'mono':{'cse':{'enabled':False}}},'unknown key':{'nosuch':{'a':1}},'report on':{'names':{'x':1}}}.items():
        sync(b,w); r,t=build(w,'o',None,c); 
        if r: print(n,'rejected',t[-200:]); continue
        k,_,_=clean('k',m,None,c); print(n,'warm==clean',RD(w)==RD(k),'==base',RD(w)==RD(b),'units',len(ngen(w)),'modules',sum(ecot(b).get(q)!=v for q,v in ecot(w).items()))
if __name__=='__main__':
    for s in sys.argv[1:]:
        a=s.split(':'); t=time.time(); globals()[a[0]](*[eval(x) for x in a[1:]]); print(f'-- {s}: {time.time()-t:.0f} s',flush=True)
