import sys,re,collections
sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; from iso import *
A,B=[(lambda F:load(F,[k for k in F if code(k)]))(frags(p)) for p in ('/tmp/fix/c/self-cap1/self.mlir','/tmp/fix/v/c-all/self.mlir')]
mask=lambda s:re.sub(r'_\$_\d+(_\d+)?','_$_H',s); ca={mask(v) for v in A.values()}; c=collections.Counter()
for k,v in B.items():
    if mask(v) in ca: continue
    f=re.findall(r'(?:_fast_evaluator|callee|callee_symbol) = @([\w$]+)|"eco.call"\([^)]*\) \{[^}]*@([\w$]+)',v)
    known={mask(x) for vv in A.values() if False for x in ()}
    t=sorted({re.sub(r'_\$_.*','',a or b) for a,b in f}); c[(re.sub(r'_\$_.*','',k),tuple(t)[:3])]+=1
for k,n in c.most_common(): print(n,k)
