import sys, collections; sys.path.insert(0,'/tmp/rel/types'); from fragcmp import *; import difflib
def tymask(x): return re.sub(r"eco\.logical_(?:param|result)_types = \[[^\]]*\]","LT",x)
t,mod=sys.argv[1:3]; B,E=frags('/tmp/ic/scale/dumps/base/out.mlir'),frags(f'/tmp/ic/scale/dumps/{t}/out.mlir')
hist=collections.Counter(); shown=0
for k in E:
    if k[2]!=mod or B.get(k)==E[k]: continue
    b,e=funcs(text(B[k])),funcs(text(E[k])); old=collections.defaultdict(list)
    nm=lambda n:re.sub(r'_\$_\d+','',n)
    for n,v in b.items():
        if e.get(n)!=v: old[nm(n)].append(tymask(mask(v)))
    left=[]
    for n,v in e.items():
        if b.get(n)==v: continue
        m=tymask(mask(v))
        if m in old[nm(n)]: old[nm(n)].remove(m)
        else: left.append((nm(n),m))
    print(mod,k[1],'unmatched new',len(left),'unmatched old',sum(map(len,old.values())))
    print(collections.Counter(n for n,_ in left).most_common(8)); print(collections.Counter({n:len(v) for n,v in old.items() if v}).most_common(8))
    for n,m in left[:400]:
        if not old[n]: hist['no counterpart '+n]+=1; continue
        a=min(old[n],key=lambda x:sum(1 for p,q in zip(x.split('\n'),m.split('\n')) if p!=q)+abs(x.count('\n')-m.count('\n'))*5)
        d=[l for l in difflib.unified_diff(a.split('\n'),m.split('\n'),lineterm='',n=0) if not l.startswith(('---','+++','@@'))]
        if shown<4: shown+=1; print('##',n); print('\n'.join(x[:330] for x in d[:6]))
        hist[len(d)]+=1
print(hist.most_common(12))
