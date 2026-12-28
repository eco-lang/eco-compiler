"""tdiff.py KEEP|run:seed:i[:direct] [regex] : per-function diff of generic MLIR (SSA names renumbered), base against edit (clean builds)"""
import sys,json,re,subprocess,random,difflib; sys.path.insert(0,'/tmp/rel/hunt'); import hunt,gen,mkzoo
def mods(a):
    if ':' not in a: j=json.load(open(a+'/mods.json')); return j['base'],j['edit'],a
    p=a.split(':'); b=mkzoo.direct() if 'direct' in p else dict(mkzoo.M); names=list(gen.OPS); i=int(p[2]); rng=random.Random(int(p[1])*100000+i)
    for _ in range(30):
        nm=names[i%len(names)] if _<8 else rng.choice(names); r=gen.OPS[nm](rng,b)
        if r and r[0]!=b: return b,r[0],r[1]
def funcs(m,tag,cfg=None):
    p='/tmp/rel/hunt/wk/td-'+tag; hunt.write(p,m); hunt.clear(p); c=dict(cfg or {}); f=p+'/c.json'; c['names']={'bundle':False}; json.dump(c,open(f,'w'))
    r=subprocess.run([hunt.ECO,'make',*hunt.FLAGS,'--config',f,f'--output={p}/t.mlir','src/Main.elm'],cwd=p,env=hunt.ENV,capture_output=True,timeout=100); assert r.returncode==0,r.stderr[-800:]
    t=subprocess.run(['/opt/llvm-mlir/bin/mlir-opt','--allow-unregistered-dialect','--mlir-print-op-generic',p+'/t.mlir'],capture_output=True,timeout=60).stdout.decode(); out={}
    for x in re.split(r'\n(?=  "[a-z_]+\.[a-z_]+")',t):
        k=re.search(r'sym_name = "([^"]+)"',x) or re.match(r'\s*"([\w.]+)"',x)
        if k:
            n={}; out.setdefault(k.group(1),'' ); out[k.group(1)]+=re.sub(r'%(arg)?\d+',lambda q:n.setdefault(q.group(0),'%'+str(len(n))),re.sub(r'#loc\S+|loc\(.*?\)|!\w+ = .*','',x))+'\n'
    return out
def show(a,rx='.',lim=60,ctx=1):
    b,e,d=mods(a); print('##',d)
    for m in sorted(set(b)|set(e)):
        if b.get(m)!=e.get(m): print('\n'.join(l for l in difflib.unified_diff(b.get(m,'').split('\n'),e.get(m,'').split('\n'),m,m,lineterm='',n=2)) if m in b and m in e else m+': '+(e.get(m) or 'gone'))
    x,y=funcs(b,'b'),funcs(e,'e')
    for k in sorted(set(x)|set(y)):
        if x.get(k)!=y.get(k) and re.search(rx,k):
            if k not in x or k not in y: print('---','gone' if k in x else 'new',k); continue
            L=[l[:260] for l in difflib.unified_diff(x[k].split('\n'),y[k].split('\n'),k,'',lineterm='',n=ctx)]; print('\n'.join(L[:lim]))
if __name__=='__main__': show(sys.argv[1],*(sys.argv[2:3] or ['.']))
