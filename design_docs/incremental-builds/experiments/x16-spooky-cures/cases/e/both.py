import pickle,re,collections
B=pickle.load(open('r45b.pkl','rb')); A=pickle.load(open('base.pkl','rb')); R=re.compile(r'@"?([\w$.]+)')
by=collections.defaultdict(set)
for k,v in B.items():
    for r in set(R.findall(v)):
        if r!=k: by[r].add(k)
c=collections.Counter(); ex=[]; txt=0
for k in B:
    if k.endswith('$psplit') and k[:-7]+'$sret' in B:
        f=k[:-7]; w=by[k]; t='nobody' if not w else 'only its own family' if w<={f,f+'$sret'} else 'others'; c[t]+=1; txt+=len(B[k]); ex.append((t,k))
print('functions with both: who calls $psplit',c,'text of the copies %.2f MB'%(txt/1e6)); print([e for e in ex if e[0]=='others'][:4])
# lost/gained direct use: calls in all functions
def calls(X): 
    n=collections.Counter()
    for k,v in X.items():
        for r in re.findall(r'callee = @"?([\w$.]+)',v):
            if r.endswith('$sret') and k!=r[:-5]: n['sret']+=1
            elif r.endswith('$psplit') and k!=r[:-7]: n['psplit']+=1
            elif r+'$sret' in X or r+'$psplit' in X: n['shim']+=1
            else: n['plain']+=1
    return n
print('call sites base',calls(A)); print('call sites new ',calls(B))
new=[k for k in B if k not in A]; print('new',len(new),'shims added',len({re.sub(r'\$(sret|psplit)$','',k) for k in new}),'gone',[k for k in A if k not in B][:5])
sh=[k for k in B if (k+'$sret' in B or k+'$psplit' in B)]; print('shims',len(sh),'text %.2f MB'%(sum(len(B[k]) for k in sh)/1e6))
