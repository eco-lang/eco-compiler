import sys,re,pickle,collections,hashlib
sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; from iso import *
F=frags('/tmp/fix/v/e-r53/self.mlir'); B=load(F,[k for k in F if code(k)]); A=pickle.load(open('/tmp/fix/e/base.pkl','rb'))
P=re.compile(r'[\w$.]*_?hoist_\$_\d+(_\d+)?')
def split(X):
    # hoists: () -> value functions with eco.caf_memo and 'hoist' names of the CafHoist form
    h={k for k in X if (k.startswith('CafHoist_hoist_$_') if X is A else re.search(r'_hoist_\$_\d+$',k) and X[k].startswith('  "func.func"() <{function_type = () ->') and k not in A)}
    body={k:re.sub(re.escape(k),'SELF',X[k]) for k in h}
    return h,body
ha,ba=split(A); hb,bb=split(B)
print('constants',len(ha),'->',len(hb),'ranked in new',[k for k in hb if re.search(r'_\d+_\d+$',k)],'distinct bodies',len(set(ba.values())),len(set(bb.values())),'bodies equal as sets',set(ba.values())==set(bb.values()))
idd=lambda s:'CONST_'+hashlib.md5(s.encode()).hexdigest()
def subst(X,h,b): 
    r=re.compile(r'[\w$.]+'); return {k:r.sub(lambda m:idd(b[m.group(0)]) if m.group(0) in h else m.group(0),v) for k,v in X.items() if k not in h}
a,b=subst(A,ha,ba),subst(B,hb,bb)
print('other functions',len(a),len(b),'same names',a.keys()==b.keys(),'text differs after replacing each constant by its body:',sum(a[k]!=b.get(k) for k in a))
d=[k for k in a if a[k]!=b.get(k)][:3]
for k in d:
    for x,y in zip(a[k].split('\n'),b.get(k,'').split('\n')):
        if x!=y: print(k,'\n  ',x[:200],'\n  ',y[:200]); break
print('same content in more than one module:',sum(n-1 for n in collections.Counter(bb.values()).values()))
