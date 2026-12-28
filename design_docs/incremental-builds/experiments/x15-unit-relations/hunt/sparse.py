"""sparse.py NAME N SEED JOBS : base = 2..5 random suites of the zoo; edit = a random operator, or one more suite. First/last-of-a-kind effects."""
import sys; sys.path.insert(0,'/tmp/rel/hunt'); import hunt,gen,mkzoo; from hunt import *
import threading,time
def sub(r,us,full):
    need=set(); st=['Main']+[u for u in us]
    imp=imports(full); m={}
    def up(q):
        for i in imp[q]:
            if i not in need: need.add(i); up(i)
    for u in us: need.add(u); up(u)
    for x in ('Effects','Ports'): need.add(x); up(x)
    m={q:full[q] for q in need}; s=full['Main']; import re
    for u in re.findall(r'line "(\w+)"',s):
        if u not in us: s=s.replace(f'import {u}\n','',1); s=re.sub(r'(\n    [\[,]) line "%s" \(%s\.results n\)'%(u,u),r'\1 @@',s)
    a=s.index('render n ='); b=s.index('init :'); s=s[:a]+'render n =\n    String.join "\\n"\n        [ '+'\n        , '.join(f'line "{u}" ({u}.results n)' for u in us)+'\n        ]\n\n\n'+s[b:]
    m['Main']=s; return m
def main():
    name,n,seed,jobs=sys.argv[1],int(sys.argv[2]),int(sys.argv[3]),int(sys.argv[4]); full=mkzoo.direct(); us=[u for u in mkzoo.uses+['Unfixed']]; L=open(f'{H}/runs/{name}.jsonl','a'); lock=threading.Lock(); tl=threading.local(); ids=iter(range(99)); names=list(gen.OPS); T0=time.time()
    def job(i):
        with lock:
            if not hasattr(tl,'d'): tl.d=f'{H}/wk/{name}-{next(ids)}'
        r=random.Random(seed*100000+i); k=r.sample(us,r.choice([1,2,3,3,4])); m=sub(r,k,full)
        for _ in range(40):
            if i%3==0: x=r.choice([u for u in us if u not in k]); e=(sub(r,k+[x],full),f'suite {x} added to {k}'); nm='add_suite'
            else: 
                nm=r.choice(names)
                try: e=gen.OPS[nm](r,m)
                except Exception: continue
            if e and e[0]!=m: break
        try:
            b=newbase(tl.d+'-b',m); o=one(b,tl.d,e[0],e[1]+('' if i%3==0 else f' (suites {k})'),nm,nm in gen.PRES,None); o['i']=i; o['suites']=k
        except Exception as x: import traceback; o=dict(i=i,op=nm,desc=e[1],EXC=traceback.format_exc()[-800:])
        if 'BUG' in o or 'EXC' in o or any(u[1]=='NOPATH' for u in o.get('U',[])):
            p=f'{H}/keep/{name}-{i}'; os.makedirs(p,exist_ok=True); json.dump(dict(base=m,edit=e[0]),open(p+'/mods.json','w'))
        with lock: L.write(json.dumps(o)+'\n'); L.flush()
    with ThreadPoolExecutor(jobs) as ex: list(ex.map(job,range(n)))
    print('done',time.time()-T0)
main()
