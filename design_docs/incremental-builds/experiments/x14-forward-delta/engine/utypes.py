# Is the type descriptor pool a union of what the units use?  utypes.py A B
import sys
R='/tmp/ic/scale/dumps/'
def load(t):
    use={};pool={};
    for l in open(R+t+'/slices'):
        c=l.rstrip('\n').split('\t')
        if c[0]=='utypes': use[c[1]]=set(c[2].split(',')) if c[2] else set()
        elif c[0]=='op' and c[1].startswith('typedesc'): pool[c[2]]=(c[1],c[3])
    return use,pool
ua,pa=load(sys.argv[1]); ub,pb=load(sys.argv[2])
A=set().union(*ua.values());B=set().union(*ub.values())
print(sys.argv[2],'used',len(A),'pool',len(pa),'pairs',sum(map(len,ua.values())),'pool minus used',len(set(pa)-A),'used minus pool',len(A-set(pa)),
 '| used new',len(B-A),'gone',len(A-B),'| pool ops new',len(set(pb)-set(pa)),'gone',len(set(pa)-set(pb)),'changed',sum(pa[k][1]!=pb[k][1] for k in pa if k in pb),'| pool units touched',len({pb[k][0] for k in pb if pa.get(k)!=pb[k]}|{pa[k][0] for k in pa if k not in pb}),'| units whose used set changed',sum(ua.get(u)!=ub.get(u) for u in set(ua)|set(ub)))
