import sys, collections; sys.path.insert(0,'/tmp/rel/types'); from fragcmp import *; import difflib
t=sys.argv[1]; B,E=frags('/tmp/ic/scale/dumps/base/out.mlir'),frags(f'/tmp/ic/scale/dumps/{t}/out.mlir'); ks=[k for k in E if B.get(k)!=E[k] and k[2] and 'typedesc' not in k[2] and k in B]
def one(k):
    b,e=funcs(text(B[k])),funcs(text(E[k])); out=[]
    gb=collections.defaultdict(list)
    for n,v in b.items(): 
        if e.get(n)!=v: gb[re.sub(r'_\$_\d+','',n)].append(mask(v))
    for n,v in e.items():
        if b.get(n)==v: continue
        s=re.sub(r'_\$_\d+','',n); m=mask(v)
        if m in gb[s]: gb[s].remove(m); out.append(('names only',k[2],s)); continue
        tm=tymask(m); hit=[x for x in gb[s] if tymask(x)==tm]
        if hit: gb[s].remove(hit[0]); out.append(('names + layout annotation only',k[2],s)); continue
        if not gb[s]: out.append(('no old function of that name',k[2],s)); continue
        a=max(gb[s],key=lambda x:difflib.SequenceMatcher(None,x[:4000],m[:4000],autojunk=False).quick_ratio()); gb[s].remove(a)
        # mask layout-only type texts
        lay=lambda x:re.sub(r'!eco\.(?:struct|record|custom|tuple)?<[^\n]*?>(?=[,)\s])','!eco.L',re.sub(r'_kind|_layout','',x))
        kind='code'
        out.append((kind,k[2],s))
    return out
def tymask(x):
    return re.sub(r"eco\.logical_(?:param|result)_types = \[[^\]]*\]","LT",x)
with ThreadPoolExecutor(6) as ex: rs=[x for r in ex.map(one,ks) for x in r]
print(t,collections.Counter(r[0] for r in rs)); print(collections.Counter(r[1] for r in rs if r[0]=='code').most_common(12))
