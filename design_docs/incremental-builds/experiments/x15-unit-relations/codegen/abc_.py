"""abc.py BASE.slices EDIT.slices [-v]: both from cold builds (all op rows). Per unit whose key changed:
specs with changed slice, ops changed / same, fragment identical?"""
import sys,re,collections
def load(p):
    sp,un,op,fr={}, {}, collections.defaultdict(dict), {}
    for l in open(p):
        c=l.rstrip('\n').split('\t')
        if c[0]=='spec': sp[c[2]]=(c[1],c[3],dict(zip(['c1','c2','c3','c4','c5','c5b'],c[4:10])))
        elif c[0]=='unit': un[c[1]]=(c[2],c[3])
        elif c[0]=='op': op[c[1]][c[2]]=c[3]
        elif c[0]=='frag': fr[c[1]]=c[2]
    return sp,un,op,fr
own=lambda s:(re.match(r'(.*_\$_\d+(?:_hoist_\d+)?)',s) or re.match(r'(.*)',s)).group(1)
def compare(b,e,verbose=False):
    (sb,ub,ob,fb),(se,ue,oe,fe)=b,e
    R=collections.Counter(); rows=[]; comp_wide=collections.Counter(); comp_need=collections.Counter(); wide=[]
    for u in ue:
        if u in ub and ub[u][0]==ue[u][0]: 
            R['key same, frag differs']+= fb.get(u)!=fe.get(u); continue
        pool=u.startswith(('typedesc','link'))
        if pool: R['pool units regenerated']+=1; R['pool identical']+=fb.get(u)==fe.get(u); continue
        A,B=ob.get(u,{}),oe[u]
        ch={s for s in B if A.get(s)!=B[s]}; gone=set(A)-set(B)
        specs=[s for s,v in se.items() if v[0]==u] if verbose else None
        rows.append((u,len(B),len(ch),len(gone),fb.get(u)==fe.get(u)))
        R['units']+=1; R['units identical (c)']+=fb.get(u)==fe.get(u); R['ops in them']+=len(B); R['ops really changed (a)']+=len(ch)
    byown=collections.defaultdict(lambda:[0,0])
    for u in oe:
        for s in oe[u]:
            byown[(u,own(s))][ob.get(u,{}).get(s)!=oe[u][s]]+=1
    for s,v in se.items():
        if s not in sb: R['specs new']+=1; continue
        if sb[s][1]==v[1]: 
            R['slice same, own op differs']+= byown[(v[0],own(s))][1]>0; continue
        cs=tuple(k for k in v[2] if v[2][k]!=sb[s][2][k]); R['slices changed']+=1
        if byown[(v[0],own(s))][1]==0: R['slice changed, own ops same']+=1; comp_wide[cs]+=1; wide.append((s,v[0],cs))
        else: comp_need[cs]+=1
    R['specs gone']=sum(s not in se for s in sb)
    return R,rows,comp_wide,comp_need,wide
if __name__=='__main__':
    b=load(sys.argv[1])
    for p in [a for a in sys.argv[2:] if a[0]!='-']:
        R,rows,w,n,wl=compare(b,load(p),False)
        print('=====',p.split('/')[-2] if p.endswith('/slices') else p,dict(R))
        print('   slice changed and ops same, by component:',{'+'.join(k):v for k,v in w.most_common(8)})
        print('   slice changed and ops changed          :',{'+'.join(k):v for k,v in n.most_common(8)})
        if '-v' in sys.argv:
            for r in rows[:40]: print('   unit %s ops %d changed %d gone %d identical %s'%r)
            for s in wl[:12]: print('   wide:',s)
