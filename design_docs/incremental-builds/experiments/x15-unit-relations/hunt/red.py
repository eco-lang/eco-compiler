"""red.py G_SEED LINE_INDEX|all : reduce a group interference to the fewest modules"""
import sys; A=sys.argv; sys.argv=['grp','0','0','0','0','1']
exec(open('/tmp/rel/hunt/grp.py').read().replace('\nmain()\n','\n'))
P=pool()
def test(ms,q,u,d=H+'/wk/red'):
    rc,_=go(d,prog(P,ms)); 
    if rc: return False
    a=frags(d+'/o.mlir').get(u); rc,_=go(d,prog(P,ms+[q])); return rc==0 and a!=frags(d+'/o.mlir').get(u)
def reduce_(ms,q,u):
    p=u.split(':')[1].split('#')[0]; rest=[m for m in ms if m!=p]; order=lambda s:[m for m in ms if m==p or m in s]
    n=2
    while rest:
        k=max(1,len(rest)//n); hit=False
        for i in range(0,len(rest),k):
            r=rest[:i]+rest[i+k:]
            if test(order(r),q,u): rest=r; hit=True; n=max(2,n-1); break
        if not hit:
            if k==1: break
            n=min(len(rest),n*2)
    return order(rest)
if __name__=='__main__':
    for i,l in enumerate(open(f'{H}/runs/g{A[1]}.jsonl')):
        o=json.loads(l)
        if o['changed'] and (A[2]=='all' or int(A[2])==i):
            for u in o['changed'][:2]: print(i,u,'<= +',o['add'],'with',reduce_(o['group'],o['add'],u),flush=True)
