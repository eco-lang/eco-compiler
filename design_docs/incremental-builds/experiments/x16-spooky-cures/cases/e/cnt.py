import pickle,re,collections,sys
A=pickle.load(open(sys.argv[1],'rb')); c=collections.Counter(); s=collections.Counter()
kind=lambda k:(re.search(r'\$(sret|psplit|hashed)$',k) or [0,'hoist' if '_hoist_' in k else 'other'])[1]
for k,v in A.items(): c[kind(k)]+=1; s[kind(k)]+=len(v)
refs=collections.Counter(r.strip('"') for k,v in A.items() for r in set(re.findall(r'@("[^"]+"|[\w$.]+)',v)) if r.strip('"')!=k)
print(len(A),sum(map(len,A.values())),dict(c),dict(s))
for w in ('sret','psplit','hashed'):
    ks=[k for k in A if kind(k)==w]; shim=lambda k:k[:-len(w)-1]
    un=[k for k in ks if refs[k]-(1 if '@'+k in A.get(shim(k),'') or '@"'+k+'"' in A.get(shim(k),'') else 0)<=0]
    both=[k for k in ks if w=='sret' and shim(k)+'$psplit' in A]
    print(w,len(ks),'called by nobody but the function in front of it:',len(un),'; plain function referenced by nobody:',sum(refs[shim(k)]==0 for k in ks),'both',len(both), 'size unused',sum(len(A[k]) for k in un))
op=collections.Counter(); 
for v in A.values(): op.update(re.findall(r'"(eco\.construct\.\w+)"',v))
print(dict(op))
