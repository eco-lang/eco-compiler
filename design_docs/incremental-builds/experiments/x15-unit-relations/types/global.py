"""Whole-program comparison: every function of the edited build against all functions of the base build."""
import sys, collections, pickle, os; sys.path.insert(0,'/tmp/rel/types'); from fragcmp import *
D='/tmp/ic/scale/dumps'
def tym(x): return re.sub(r"eco\.logical_(?:param|result)_types = \[[^\]]*\]","LT",x)
nm=lambda n:re.sub(r'_\$_\d+(_\d+)?','',n)
def load(F,ks):
    with ThreadPoolExecutor(10) as ex: return dict(zip(ks,ex.map(lambda k:funcs(text(F[k])),ks)))
B=frags(f'{D}/base/out.mlir')
for t in sys.argv[1:]:
    E=frags(f'{D}/{t}/out.mlir'); ks=[k for k in E if B.get(k)!=E[k] and k[2] and 'typedesc' not in k[2]]; kb=[k for k in B if E.get(k)!=B[k] and k[2] and 'typedesc' not in k[2]]
    fb={n:(k,v) for k,d in load(B,kb).items() for n,v in d.items()}; fe={n:(k,v) for k,d in load(E,ks).items() for n,v in d.items()}
    pool=[(n,k,v) for n,(k,v) in fb.items() if not(n in fe and fe[n][1]==v)]; c=collections.Counter(); left=[(n,k,v) for n,(k,v) in fe.items() if not(n in fb and fb[n][1]==v)]
    c['total in those units']=len(fe); c['same']=len(fe)-len(left); moved=0; needed=set()
    for lab,f in (('names only',mask),('names+annotation',lambda v:tym(mask(v)))):
        idx=collections.defaultdict(list)
        for x in pool: idx[f(x[2])].append(x)
        rest=[]
        for x in left:
            q=idx[f(x[2])]
            if q: y=q.pop(); pool.remove(y); c[lab]+=1; moved+=y[1]!=x[1]
            else: rest.append(x)
        left=rest
    c['real']=len(left); needed={x[1] for x in left}
    print(f'{t:8} units with a changed fragment {len(ks):3} | functions {dict(c)} | renamed ones that also moved to another unit {moved} | units holding a real change {len(needed)}')
    print('    real by module:', collections.Counter(x[1][2].split(":")[-1] for x in left).most_common(7)); pickle.dump(([(n,k,v) for n,k,v in left],pool),open(f'runs/left-{t}.pkl','wb'))
