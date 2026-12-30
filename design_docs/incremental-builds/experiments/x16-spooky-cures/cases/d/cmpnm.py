import sys,re
def load(t):
    d={}
    for l in open(f'/tmp/fix/d/size/{t}.nm'):
        p=l.split()
        if len(p)==4 and p[2] in 'tT': d[p[3]]=int(p[1],16)
    return d
a=load(sys.argv[1])
for t in sys.argv[2:]:
    b=load(t)
    diff=[(b[k]-a[k],k) for k in a if k in b and a[k]!=b[k]]
    print(t,'functions',len(a),'->',len(b),'only before',len(set(a)-set(b)),'only after',len(set(b)-set(a)),'size differs',len(diff),'smaller',sum(x<0 for x,_ in diff),'net',sum(x for x,_ in diff), 'total',sum(b.values())-sum(a.values()))
    diff.sort(key=lambda x:-abs(x[0])); print('   ',[(x,k[:50]) for x,k in diff[:5]])
