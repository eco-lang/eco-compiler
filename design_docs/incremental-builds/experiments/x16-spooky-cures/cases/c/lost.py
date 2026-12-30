"""lost.py SELF.mlir: source functions with the same number of copies as before but fewer direct calls"""
import sys,re,collections
sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; from iso import *
A,B=[(lambda F:load(F,[k for k in F if code(k)]))(frags(p)) for p in ('/tmp/ic/base/cold.mlir',sys.argv[1])]
nm=lambda k:re.sub(r'_\$_.*','',k)
def tot(F):
    n,d,p,h=[collections.Counter() for _ in range(4)]
    for k,v in F.items():
        g=nm(k); n[g]+=1; d[g]+=v.count('"singleton_fast"')+v.count('"eco.call"')+len(re.findall(r'callee = @',v)); p[g]+=v.count('"segmentation_unknown"')+v.count('"generic_apply"'); h[g]+=v.count('_stage_hint')
    return n,d,p,h
a,b=tot(A),tot(B)
print('copies the same, fewer direct calls:',[(g,a[1][g],b[1][g],'indirect',a[2][g],b[2][g]) for g in a[0] if a[0][g]==b[0][g] and b[1][g]<a[1][g]])
print('copies the same, more indirect calls:',[(g,a[2][g],b[2][g]) for g in a[0] if a[0][g]==b[0][g] and b[2][g]>a[2][g]])
print('copies fewer and more indirect calls:',[(g,a[0][g],b[0][g],a[2][g],b[2][g]) for g in a[0] if a[0][g]!=b[0][g] and b[2][g]>a[2][g]])
print('hints',sum(a[3].values()),sum(b[3].values()))
