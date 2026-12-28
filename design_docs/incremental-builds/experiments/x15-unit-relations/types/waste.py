import sys, re, os, collections; sys.path.insert(0,'/tmp/rel'); from h import frags
D='/tmp/ic/scale/dumps'
def keys(t):
    r={}
    for l in open(f'{D}/{t}/slices'):
        c=l.rstrip('\n').split('\t')
        if c[0]=='unit': r[c[1]]=c[2]
    return r
def specs(t):
    r={}
    for l in open(f'{D}/{t}/slices'):
        if l.startswith('spec\t'):
            c=l.rstrip('\n').split('\t'); r[c[2]]=(c[1],c[3],c[4:10])
    return r
B=frags(f'{D}/base/out.mlir'); BK=keys('base'); BS=specs('base')
print('units',len(B),'keys',len(BK), list(B)[:2], list(BK)[:2])
lab={}
for k in B:
    for q in (f'{k[2]}#{k[1]}', f'typedesc#{k[1]}' , f'hoisted#{k[1]}'):
        if q in BK and (q.startswith(k[2]) if k[2] else True): lab.setdefault(q,k)
print('edit | code units: key changed | of those bytes identical | bytes differ | bytes differ but key same || specs with changed slice: total, c1 only, c4/c5/c3 only | pool units changed')
for t in sorted(x for x in os.listdir(D) if x!='base' and os.path.exists(f'{D}/{x}/DONE')):
    F=frags(f'{D}/{t}/out.mlir'); K=keys(t); S=specs(t)
    code=lambda u: not u.startswith('typedesc') and not u.startswith('link')
    ch=[u for u in K if code(u) and BK.get(u)!=K[u]]
    def f(X,u):
        nm,bu=u.rsplit('#',1); q=[x for x in X if x[1]==int(bu) and (x[2]==nm)]
        return X[q[0]] if len(q)==1 else None
    miss=[u for u in ch if f(F,u) is None]
    same=[u for u in ch if f(F,u) is not None and f(B,u)==f(F,u)]; diff=[u for u in ch if u not in same]
    bad=[u for u in K if code(u) and u not in ch and f(B,u)!=f(F,u)]
    sc=[s for s in S if s in BS and S[s][1]!=BS[s][1]]
    cc=collections.Counter(','.join(n for n,a,b in zip(['c1','c2','c3','c4','c5','c5b'],S[s][2],BS[s][2]) if a!=b) for s in sc)
    pool=[u for u in K if not code(u) and BK.get(u)!=K[u]]
    print(f'{t:8} | {len(ch):3} | {len(same):3} | {len(diff):3} | {len(bad)} || {len(sc)} new {len([s for s in S if s not in BS])} gone {len([s for s in BS if s not in S])} {dict(cc.most_common(5))} | pool {len(pool)} nofrag {len(miss)}')
