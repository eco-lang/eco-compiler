"""For each self-compile edit: which specs were translated again, which slices and units changed, against the unedited build."""
import sys, os, collections; sys.path.insert(0, '/tmp/ic/trace/tools'); import state as S
W='/tmp/ic/trace/self/'
def recs(p):
    st=S.state(S.entries(p)['state'])[2]; return {(h,x['name'],x['key']):x['body'] for h,s in st.items() for x in s['specs'] if x['body']}, {h:s['bytes'] for h,s in st.items()}
def rows(f):
    sp,ca={},{}
    for l in open(f):
        c=l.rstrip('\n').split('\t')
        if c[0]=='spec': sp[c[2]]=(c[1],c[3],c[4:10])
        elif c[0]=='cache': ca[c[1]]=c[2]
    return sp,ca
B,BB=recs('/tmp/ic/base/project'); DB=S.defs(S.entries('/tmp/ic/base/project')['defs'])[1]; SB,_=rows(W+'none.slices')
for e in sys.argv[1:]:
    N,NB=recs(W+e); D=S.defs(S.entries(W+e)['defs'])[1]; sp,ca=rows(W+e+'.slices')
    new=[k for k in N if k not in B]; st=[k for k in N if k in B and N[k]['static']!=B[k]['static']]; lo=[k for k in N if k in B and N[k]['static']==B[k]['static'] and N[k]['logged']!=B[k]['logged']]
    same=[k for k in st+lo if N[k]['blob']==B[k]['blob']]
    ch=[s for s in sp if s in SB and sp[s][1]!=SB[s][1]]; nw=[s for s in sp if s not in SB]; miss=[u for u,x in ca.items() if x!='hit']
    comp=collections.Counter(','.join(c for c,a,b in zip(['c1','c2','c3','c4','c5','c5b'],sp[s][2],SB[s][2]) if a!=b) for s in ch)
    print(f"== {e}: records {len(N)}; new key {len(new)}, static {len(st)}, logged only {len(lo)}, gone {len([k for k in B if k not in N])}; item text same though translated {len(same)}")
    print('   translated:', ', '.join(sorted({k[1] for k in new+st+lo}))[:420])
    print('   sections differing', sum(NB[h]!=BB.get(h) for h in NB), 'of', len(NB), '| definition modules differing', sum(D[m]!=DB.get(m) for m in D), 'of', len(D))
    print(f"   specs sliced {len(sp)}; slices changed {len(ch)} {dict(comp)}, new {len(nw)}, gone {len([s for s in SB if s not in sp])}; specs in missed units {sum(sp[s][0] in miss for s in sp)}")
    print(f"   units looked up {len(ca)}, not found {len(miss)}:", ', '.join(miss)[:300])
