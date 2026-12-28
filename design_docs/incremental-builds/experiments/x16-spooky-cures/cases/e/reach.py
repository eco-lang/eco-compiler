import pickle,re,sys,collections
R=re.compile(r'@"?([\w$.]+)')
def go(p):
    A=pickle.load(open(p,'rb')); ref={k:{r for r in R.findall(v) if r in A} for k,v in A.items()}
    roots=[k for k,v in A.items() if 'sym_visibility = "private"' not in v.split('\n')[0]]+[k for k in A if re.search(r'(^main|_main_\$_|^eco_|^__eco)',k)]
    seen=set(roots); st=list(seen)
    while st:
        for r in ref[st.pop()]:
            if r not in seen: seen.add(r); st.append(r)
    kind=lambda k:(re.search(r'\$(sret|psplit|hashed)$',k) or [0,'plain'])[1]
    print(p,len(A),'reachable',len(seen),'text %.2f'%(sum(len(A[k]) for k in seen)/1e6),collections.Counter(map(kind,seen)),'roots',len(roots)); return A,seen
A,sa=go('base.pkl'); B,sb=go(sys.argv[1])
cp=[k for k in sb if k.endswith('$sret') and k[:-5]+'$psplit' in B]; print('both workers reachable',len(cp))
op=lambda X,s:sum(len(re.findall(r'"eco\.construct\.',X[k])) for k in s); print('construct ops reachable',op(A,sa),op(B,sb))
