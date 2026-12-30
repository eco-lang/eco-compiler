import sys; sys.argv=['grp','0','0','0','0','1']
exec(open('/tmp/rel/hunt/grp.py').read().replace('\nmain()\n','\n'))
P=pool(); T1=set(f[:-4] for f in os.listdir(T)); ns=[m for m in sorted(P) if m not in T1]; k=iter(range(9)); import threading; tl=threading.local()
def t1(m):
    if not hasattr(tl,'d'): tl.d=f'{H}/wk/good-{next(k)}'
    return m if go(tl.d,prog(P,[m]))[0] else None
with ThreadPoolExecutor(3) as ex: bad=[x for x in ex.map(t1,ns) if x]
json.dump(bad,open(H+'/badmods.json','w')); print(len(ns),'tested; fail alone:',bad)
