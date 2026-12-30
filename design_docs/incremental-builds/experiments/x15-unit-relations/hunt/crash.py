import sys; A=sys.argv; sys.argv=['grp','0','0','0','0','1']
exec(open('/tmp/rel/hunt/grp.py').read().replace('\nmain()\n','\n'))
P=pool(); names=sorted(P); seed,g,N,AD=map(int,A[1:5]); r=random.Random(seed*1000+g); ms=r.sample(names,N+AD)[:N]; d=H+'/wk/crash'
def bad(s):
    rc,t=go(d,prog(P,s)); return ('[0x' in t),t
b,t=bad(ms); i=t.find('Compiling'); print(b,re.sub(r'\n/tmp/ic.*','',t[i:i+1500]))
n=2
while len(ms)>1:
    k=max(1,len(ms)//n); hit=False
    for i in range(0,len(ms),k):
        s=ms[:i]+ms[i+k:]
        if s and bad(s)[0]: ms=s; hit=True; n=max(2,n-1); break
    if not hit:
        if k==1: break
        n=min(len(ms),2*n)
print('minimal:',ms); b,t=bad(ms); print(re.sub(r'\n/tmp/ic.*','',t[t.find('Compiling'):])[:900])
