"""usage: hunt.py RUNNAME N SEED [--chain] [--jobs 4] [--ops a,b,c] : N random edits, one JSON line each to runs/RUNNAME.jsonl"""
import sys, os, json, random, subprocess, hashlib, glob, re, struct, time, argparse, shutil
sys.dont_write_bytecode=True
sys.path[:0]=['/tmp/rel/hunt','/tmp/ic/trace/tools']
import state as S, gen, mkzoo
from concurrent.futures import ThreadPoolExecutor
H='/tmp/rel/hunt'; ECO='/tmp/ic/bin/eco-cur'; RUN='/work/build/runtime/src/codegen/eco-run'; ELM='/work/build/toolchain/bin/elm'
ENV=dict(os.environ,ECO_HOME=H+'/eco-home',ELM_HOME=H+'/elm-home',ECO_RUN_CRASH_REPORT='0')
FLAGS=['--optimize','--debug']
def frags(p):
    b=open(p,'rb').read(); n=struct.unpack_from('<I',b,8)[0]; q=12; out={}
    for _ in range(n):
        k,bu,ln=struct.unpack_from('<III',b,q); q+=12; nm=b[q:q+ln].decode(); q+=ln; off,le=struct.unpack_from('<QQ',b,q); q+=32; out[f'{ {0:"typedesc",1:"hoisted"}.get(k,k) if not nm else nm}#{bu}' if nm or k in(0,1) else f'k{k}#{bu}']=hashlib.md5(b[off:off+le]).hexdigest()
    return out
def build(proj,tag,flags=None,cfg=None):
    c=f'{proj}/{tag}.cfg.json'; j=dict(cfg or {}); j['names']={'slicesDump':f'{proj}/{tag}.slices'}; json.dump(j,open(c,'w'))
    r=subprocess.run([ECO,'make',*(FLAGS if flags is None else flags),'--config',c,f'--output={proj}/{tag}.mlir','src/Main.elm'],cwd=proj,env=ENV,stdin=subprocess.DEVNULL,capture_output=True,timeout=100)
    t=(r.stdout+r.stderr).decode(errors='replace').replace('\r','\n'); return r.returncode,re.sub(r'(?s)\[gc-stats\].*','',t)
def rows(p):
    sp,ca,un={},{},{}
    for l in open(p).read().splitlines():
        c=l.split('\t')
        if c[0]=='spec': sp[c[2]]=(c[1],c[3],dict(zip(['c1','c2','c3','c4','c5','c5b'],c[4:10])))
        elif c[0]=='cache': ca[c[1]]=c[2]
        elif c[0]=='frag': un[c[1]]=c[2]
    return sp,ca,un
def run(p):
    try: r=subprocess.run([RUN,'--optimize','--no-cache','--jit-threads=2',p],env=ENV,stdin=subprocess.DEVNULL,capture_output=True,timeout=60)
    except subprocess.TimeoutExpired: return 'TIMEOUT'
    t=re.sub(r'(?s)=== GC Statistics ===.*','',r.stdout.decode(errors='replace'))+r.stderr.decode(errors='replace'); return '\n'.join(l for l in t.split('\n') if l.strip() and not l.startswith('[g') and not l.startswith('[caf'))+f'\nrc={r.returncode}'
def elm(proj,mods):
    write(proj,mods); r=subprocess.run([ELM,'make','--output=m.js','src/Main.elm'],cwd=proj,env=ENV,stdin=subprocess.DEVNULL,capture_output=True,timeout=60)
    if r.returncode: return 'ELM FAILS '+r.stderr.decode()[-300:]
    r=subprocess.run(['node',H+'/run.js','m.js'],cwd=proj,capture_output=True,timeout=20); return '\n'.join(l for l in r.stdout.decode().split('\n') if l.strip() and 'DEV mode' not in l)+f'\nrc={r.returncode}'
def write(proj,mods):
    os.makedirs(proj+'/src',exist_ok=True); 
    if not os.path.exists(proj+'/elm.json'): shutil.copy(H+'/zoo/elm.json',proj)
    have={f[:-4] for f in os.listdir(proj+'/src')}
    for m in have-set(mods): os.remove(f'{proj}/src/{m}.elm')
    for m,s in mods.items():
        p=f'{proj}/src/{m}.elm'
        if m not in have or open(p).read()!=s: open(p,'w').write(s)
def sync(a,b):
    os.makedirs(b,exist_ok=True)
    def files(r): return {os.path.relpath(os.path.join(d,f),r) for d,_,fs in os.walk(r) for f in fs}
    A,B=files(a),files(b)
    for f in B-A: os.remove(b+'/'+f)
    for f in A:
        if f in B:
            x,y=os.stat(a+'/'+f),os.stat(b+'/'+f)
            if x.st_size==y.st_size and x.st_mtime_ns==y.st_mtime_ns: continue
        else: os.makedirs(os.path.dirname(b+'/'+f),exist_ok=True)
        shutil.copy2(a+'/'+f,b+'/'+f)
def clear(proj):
    os.makedirs(H+'/empty',exist_ok=True); os.makedirs(proj+'/eco-stuff',exist_ok=True); sync(H+'/empty',proj+'/eco-stuff')
def imports(mods): return {q:{i for i in re.findall(r'(?m)^import ([\w.]+)',s) if i in mods} for q,s in mods.items()}
def distance(m0,m1):
    imp=imports(m0)
    for q,s in imports(m1).items(): imp.setdefault(q,set()).update(s)
    ed={q for q in set(m0)|set(m1) if m0.get(q)!=m1.get(q)}
    def up(q,seen):
        for i in imp.get(q,()):
            if i not in seen: seen.add(i); up(i,seen)
        return seen
    U={q:up(q,set()) for q in imp}
    def d(q):
        if q is None: return 'POOL'
        if q not in imp: return 'PACKAGE'
        if q in ed: return 'self'
        if imp[q]&ed: return 'importer'
        if U[q]&ed: return 'indirect'
        if any(q in U[e] for e in ed): return 'IMPORTED'
        return 'NOPATH'
    return d,sorted(ed)
def umod(u):
    m=re.match(r'(?:author/project:)?([A-Z][\w.]*)#',u)
    if m: return m.group(1)
    if re.match(r'(typedesc|hoisted|link|k\d+|\d+)',u): return None
    return 'pkg'
def recs(p):
    e=S.entries(p); st=S.state(e['state'])[2]; return {(x['name'],x['key']):x for s in st.values() for x in s['specs'] if x['body']}
def blank(t):
    out='';i=0
    while i<len(t):
        if t.startswith('-{',i):
            d=0;j=i+1
            while True:
                d+=(t[j]=='{')-(t[j]=='}'); j+=1
                if d==0: break
            out+='-{}'; i=j
        else: out+=t[i]; i+=1
    return out
def ecot(p): return {os.path.basename(f)[:-5].replace('-','.'):os.stat(f).st_mtime_ns for f in glob.glob(p+'/eco-stuff/**/*.ecot',recursive=True)}
def hist(l):
    h={}
    for x in l: h[x]=h.get(x,0)+1
    return h
class Base:
    def __init__(s,proj,mods):
        s.proj,s.mods=proj,mods; s.frags=frags(proj+'/o.mlir'); s.rows=rows(proj+'/o.slices'); s.recs=recs(proj); s.ecot=ecot(proj); s.out=None
def newbase(proj,mods):
    write(proj,mods); clear(proj); r,t=build(proj,'o'); assert r==0,t; b=Base(proj,mods); b.out=run(proj+'/o.mlir'); return b
def compare(base,w,mods,warmtag='o'):
    """facts about the warm build in w against base"""
    d,ed=distance(base.mods,mods); mt=ecot(w); f=frags(w+'/o.mlir'); sp,ca,_=rows(w+'/o.slices'); o=dict(edited=ed)
    o['M']=[(q,d(q)) for q in mt if base.ecot.get(q)!=mt[q]]
    rz=recs(w); o['S']=[(z['name'],z['type'][:200],'new' if q not in base.recs else '+'.join(x for x in('static','logged') if base.recs[q]['body'][x]!=z['body'][x]),d(z['name'].rsplit('.',1)[0]) ) for q,z in rz.items() if q not in base.recs or any(base.recs[q]['body'][x]!=z['body'][x] for x in('static','logged'))]
    bl=lambda x:hashlib.md5(blank(x['type']).encode()).hexdigest()[:8]; o['Snew']=[(z['name'],bl(z)) for q,z in rz.items() if q not in base.recs]; o['Sgone']=[(z['name'],bl(z)) for q,z in base.recs.items() if q not in rz]
    BS=base.rows[0]; o['slices']=[(s,sp[s][0],d(umod(sp[s][0])),'new' if s not in BS else ','.join(q for q in sp[s][2] if sp[s][2][q]!=BS[s][2][q])+('' if BS[s][0]==sp[s][0] else ' moved')) for s in sp if s not in BS or sp[s][1]!=BS[s][1] or BS[s][0]!=sp[s][0]]; o['slgone']=[(s,BS[s][0],d(umod(BS[s][0]))) for s in BS if s not in sp]
    fk=lambda u:u if u in f else next((x for x in f if x.endswith(u) or u.endswith(x)),None)
    o['U']=[(u,d(umod(u)),'?' if fk(u) is None else 'new' if fk(u) not in base.frags else 'same' if base.frags[fk(u)]==f[fk(u)] else 'differs') for u,s in ca.items() if s!='hit']
    o['F']=[(u,d(umod(u))) for u in f if base.frags.get(u)!=f[u]]; o['Fgone']=[(u,d(umod(u))) for u in base.frags if u not in f]; return o
def one(base,wd,mods,desc,opname,pres,keep):
    w,k=wd+'/w',wd+'/k'; o=dict(op=opname,desc=desc,pres=pres); sync(base.proj,w); write(w,mods); rw,tw=build(w,'o')
    write(k,mods); clear(k); shutil.copy(base.proj+'/eco-stuff/0.3.0/d.dat',k+'/eco-stuff/d.dat') if False else None
    rk,tk=build(k,'o')
    if rw or rk:
        i=tk.find('\n-- '); o.update(fail=True,rc=(rw,rk),err=tk[i:i+700]); 
        if (rw==0)!=(rk==0): o['BUG']='exit codes differ'
        elif not re.search(r'\n-- [A-Z]',tk): o['BUG']='compiler crash? '+tk[-500:]
    else:
        o['wc']=open(w+'/o.mlir','rb').read()==open(k+'/o.mlir','rb').read(); o['eb']=open(w+'/o.mlir','rb').read()==open(base.proj+'/o.mlir','rb').read()
        o.update(compare(base,w,mods)); o['out']=run(k+'/o.mlir')
        if not o['wc']:
            o['BUG']='warm != clean'; o['outw']=run(w+'/o.mlir'); fw,fk=frags(w+'/o.mlir'),frags(k+'/o.mlir'); o['wcdiff']=[u for u in {**fw,**fk} if fw.get(u)!=fk.get(u)]
        if o['out']!=base.out or not pres:
            e=o['elm']=elm(wd+'/e',mods)
            if e!=o['out']: o['BUG']=o.get('BUG','')+' differs from stock Elm'
        if pres and o['out']!=base.out: o['changed']=True
    if 'BUG' in o or keep:
        p=f'{H}/keep/{keep or "x"}'; os.makedirs(p,exist_ok=True); json.dump(dict(base=base.mods,edit=mods),open(p+'/mods.json','w')); o['kept']=p
    return o
def main():
    a=argparse.ArgumentParser(); a.add_argument('name'); a.add_argument('n',type=int); a.add_argument('seed',type=int); a.add_argument('--chain',type=int,default=0); a.add_argument('--jobs',type=int,default=4); a.add_argument('--ops'); a.add_argument('--direct',action='store_true'); a.add_argument('--dev',action='store_true'); a.add_argument('--secs',type=float,default=1e9); a=a.parse_args()
    names=a.ops.split(',') if a.ops else list(gen.OPS); os.makedirs(H+'/runs',exist_ok=True); t0=time.time(); FLAGS[:]=[] if a.dev else FLAGS; L=open(f'{H}/runs/{a.name}.jsonl','a')
    base=newbase(f'{H}/wk/base-{a.name}',mkzoo.direct() if a.direct else dict(mkzoo.M)); print('base ok',time.time()-t0,flush=True); import threading; tl=threading.local(); ids=iter(range(99)); lock=threading.Lock()
    def job(i):
        if time.time()-t0>a.secs: return
        with lock:
            if not hasattr(tl,'d'): tl.d=f'{H}/wk/{a.name}-{next(ids)}'
        rng=random.Random(a.seed*100000+i)
        for _ in range(30):
            nm=names[i%len(names)] if _<8 else rng.choice(names); r=gen.OPS[nm](rng,base.mods)
            if r and r[0]!=base.mods: break
        try: o=one(base,tl.d,r[0],r[1],nm,nm in gen.PRES,None); o['i']=i
        except Exception as e: import traceback; o=dict(i=i,op=nm,desc=r[1],EXC=traceback.format_exc()[-800:])
        if 'BUG' in o or 'EXC' in o:
            p=f'{H}/keep/{a.name}-{i}'; os.makedirs(p,exist_ok=True); json.dump(dict(base=base.mods,edit=r[0]),open(p+'/mods.json','w')); o['kept']=p
        with lock: L.write(json.dumps(o)+'\n'); L.flush()
        return o
    with ThreadPoolExecutor(a.jobs) as ex: rs=[o for o in ex.map(job,range(a.n)) if o]
    print(len(rs),'edits',round(time.time()-t0),'s; fail',sum('fail' in o for o in rs),'EXC',sum('EXC' in o for o in rs),'BUG',sum('BUG' in o for o in rs),'changed',sum('changed' in o for o in rs))
    for o in rs:
        if 'BUG' in o or 'EXC' in o or 'changed' in o: print(o['i'],o['op'],o['desc'],o.get('BUG',''),o.get('EXC',''),'CHANGED' if 'changed' in o else '')
if __name__=='__main__': main()
