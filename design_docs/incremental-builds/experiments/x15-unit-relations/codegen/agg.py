import sys,os,collections; sys.path.insert(0,'/tmp/rel/codegen'); from abc_ import load,own
D='/tmp/ic/scale/dumps/'; b=load(D+'base/slices'); T=collections.Counter()
print('edit | units redone | identical | only because of specs new/gone in it | ops in them | ops changed | specs in them | slices changed+new')
for e in sorted(os.listdir(D)):
    if e=='base': continue
    x=load(D+e+'/slices'); (sb,ub,ob,fb),(se,ue,oe,fe)=b,x
    cnt=collections.Counter(v[0] for v in se.values()); ch=collections.Counter(v[0] for s,v in se.items() if s in sb and sb[s][1]!=v[1]); nw=collections.Counter(v[0] for s,v in se.items() if s not in sb)
    r=collections.Counter()
    for u in ue:
        if u.startswith(('typedesc','link')) or (u in ub and ub[u][0]==ue[u][0]): continue
        r['u']+=1; r['i']+=fb.get(u)==fe[u]; r['n']+=ch[u]==0; r['o']+=len(oe[u]); r['c']+=sum(ob.get(u,{}).get(s)!=h for s,h in oe[u].items()); r['s']+=cnt[u]; r['k']+=ch[u]+nw[u]
    T.update(r) if e!='x12-e4' else None
    print(e,*[r[k] for k in 'uinocsk'],sep=' | ')
print('all but x12-e4',*[T[k] for k in 'uinocsk'],sep=' | ')
c=collections.Counter(v[0] for v in b[0].values()); xs=sorted(c.values()); print('specs per unit: units',len(xs),'median',xs[len(xs)//2],'max',xs[-1],'elm/core:List units',sum('elm/core:List#' in u for u in c))
m=collections.Counter(u.rsplit('#',1)[0] for u in c.elements()); near=[(k,n) for k,n in m.items() if any(0<=p-n<=5 for p in (256,512,1024,2048,4096,8192))]; print('modules within 5 specs of a doubling:',near)
