import sys,pickle,collections,re,hashlib; sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; import state as S
D='/tmp/ic/scale/dumps'
def section_shapes(b):
    r=S.R(b); strings=r.lst(r.text); rows=r.lst(r.row); r.lst(r.h); memo={}; full={}
    P=['i','f','v','c','v','v']
    def sh(i,top):
        if i<6: return P[i]
        k=(i,top)
        if k in memo: return memo[k]
        t,ns,st,ks=rows[i]
        if t==12:   # arrow: lambda set members in full (their own types as shapes), arguments and result as shapes
            n=ns[1] if ns[0]>=2 else 0
            v='('+','.join(sh(x,False) for x in ks[n:-1])+'-'+str(ns[0])+'{'+','.join(mem(x) for x in ks[:n])+'}>'+sh(ks[-1],False)+')'
        else: v='v'
        memo[k]=v; return v
    def mem(i):
        if i<6: return P[i]
        if i in full: return full[i]
        t,ns,st,ks=rows[i]
        if t<=12: v=sh(i,False)
        else: v='m%d:%s:%s[%s]'%(t,'.'.join(map(str,ns)),'/'.join(strings[j] for j in st),','.join(mem(x) for x in ks))
        full[i]=v; return v
    names,out=[],[]
    for _ in range(r.u()):
        fl=r.u()
        if not fl&1: names=r.lst(r.u)
        filing=r.u(); key=r.h(); has=bool(fl&2)
        if has:
            if not fl&4: r.h()
            if r.lst(r.u): r.h()
            r.lst(r.u); r.lst(r.u); r.lst(r.u); r.u(); r.u(); r.raw(r.u())
        name='.'.join(strings[i] for i in names[2:]) if len(names)==4 else '.'+strings[names[0]]
        out.append((name,key,sh(filing,True),S.show(strings,rows,filing),has))
    return out
if __name__=='__main__':
    pay=S.entries('/tmp/ic/base/project')['state']; r=S.R(pay); r.u(); r.text(); idx=r.lst(lambda:(r.text(),r.u())); specs=[]
    for h,n in idx: specs+=section_shapes(r.raw(n))
    ids={}; sym={}
    for l in open(D+'/base/loop'):
        if l.startswith('key\t'): _,i,h=l.rstrip('\n').split('\t'); ids[h]=i
    for l in open(D+'/base/loop.items'):
        if l.startswith('sym\t'): _,i,s=l.rstrip('\n').split('\t'); sym[i]=s
    hit=[(n,sh,ty,sym[ids['%d.%d'%k]]) for n,k,sh,ty,has in specs if '%d.%d'%k in ids and ids['%d.%d'%k] in sym]
    print('specs',len(specs),'joined with a symbol',len(hit)); pickle.dump(hit,open('hit.pkl','wb'))
