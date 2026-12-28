"""Is the renaming consistent? Refine labels: a function's label is a hash of its body with every symbol replaced by the label of
what it names. Functions that really changed are pinned to their source name. Then compare the labels of old and new program."""
import sys, collections, pickle, hashlib; sys.path.insert(0,'/tmp/rel/types'); from fragcmp import *
D='/tmp/ic/scale/dumps'; tym=lambda x: re.sub(r"eco\.logical_(?:param|result)_types = \[[^\]]*\]","LT",x)
def load(F,ks):
    with ThreadPoolExecutor(10) as ex: return {n:v for d in ex.map(lambda k:funcs(text(F[k])),ks) for n,v in d.items()}
code=lambda k:k[2] and 'typedesc' not in k[2]
H=lambda s:hashlib.md5(s.encode()).hexdigest()
def prep(fs):
    out={}
    for n,v in fs.items():
        v=tym(re.sub(r'__eco_type_[0-9a-f_]+','__eco_type_T',v)); v=v.replace(f'sym_name = "{n}"','sym_name = SELF')
        parts=re.split(r'(@"?[\w$.]+"?)',v); refs=[p.strip('@"') for p in parts[1::2]]; out[n]=(parts[0::2],refs)
    return out
nm=lambda n:re.sub(r'_\$_\d+(_\d+)?','_$_H',n)
def refine(P,pin,fixed,rounds):
    L={n:nm(n) for n in P}
    for i in range(rounds):
        N={}
        for n,(tx,rs) in P.items():
            if n in pin: N[n]='PIN'+nm(n)
            else: N[n]=H('\0'.join(re.sub(r'_\$_\d+(_\d+)?','_$_H',t) for t in tx)+'|'+'\0'.join(L.get(r,r) for r in rs)+nm(n))
        a,b=len(set(L.values())),len(set(N.values())); L=N
        if i>3 and a==b: break
    return L,i
if __name__=='__main__':
    B=frags(f'{D}/base/out.mlir'); FB=load(B,[k for k in B if code(k)]); PB=prep(FB); print('base functions',len(PB))
    for t in sys.argv[1:]:
        E=frags(f'{D}/{t}/out.mlir'); FE=dict(FB); ch=[k for k in E if code(k) and B.get(k)!=E[k]]; gone=[k for k in B if code(k) and B[k]!=E.get(k)]
        for n in load(B,gone): FE.pop(n,None)
        FE.update(load(E,ch)); PE=prep(FE)
        left,pool=pickle.load(open(f'runs/left-{t}.pkl','rb')); pinE={x[0] for x in left}; pinB={n for n in PB if nm(n) in {nm(x) for x in pinE} and n in {p[0] for p in pool}}
        LB,i=refine(PB,pinB,None,40); LE,j=refine(PE,pinE,None,40)
        cb=collections.Counter(LB.values()); ce=collections.Counter(LE.values())
        un=sum((ce-cb).values()); un2=sum((cb-ce).values()); print(f'{t}: {len(PE)} functions after the edit, rounds {i},{j}; labels without a partner: new side {un}, old side {un2}; pinned {len(pinE)},{len(pinB)}')
        inv=ce-cb; print('   examples:',[nm(n) for n,l in LE.items() if l in inv][:8])
    # duplicates in the base program
    L,i=refine(PB,set(),None,60); g=collections.defaultdict(list)
    for n,l in L.items(): g[l].append(n)
    dup=sum(len(v)-1 for v in g.values()); size=lambda n:len(FB[n]); tot=sum(map(size,FB)); ds=sum(sum(map(size,v[1:])) for v in g.values())
    print(f'base: {len(PB)} functions, {len(g)} classes equal up to names; {dup} superfluous copies ({100*dup/len(PB):.1f}%), {100*ds/tot:.1f}% of the printed text')
    byn=collections.Counter(re.sub(r'_\$_.*','',v[0]) for v in g.values() for _ in v[1:]); print(byn.most_common(14))
