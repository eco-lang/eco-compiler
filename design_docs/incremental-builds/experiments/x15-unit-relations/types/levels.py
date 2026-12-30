"""Names at several levels of detail. REC: the type in full, but every record written as 'v'. SLOT: REC, and custom types and String as 'v' unless
they have type arguments that carry a function. SHAPE: only arrows and slots (shape.py)."""
import sys,pickle,collections,re; sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; import state as S; from iso import *
D='/tmp/ic/scale/dumps'
def shapes(b):
    r=S.R(b); strings=r.lst(r.text); rows=r.lst(r.row); r.lst(r.h); m={}
    P=['i','f','b','c','s','u']; Q=['i','f','v','c','v','v']
    def g(i,lv):
        if i<6: return (P if lv=='REC' else Q)[i]
        k=(i,lv)
        if k in m: return m[k]
        t,ns,st,ks=rows[i]
        if t==12:
            n=ns[1] if ns[0]>=2 else 0; v='('+','.join(g(x,lv) for x in ks[n:-1])+'-'+str(ns[0])+'{'+','.join(g(x,lv) for x in ks[:n])+'}>'+g(ks[-1],lv)+')'
        elif t==10:
            fs=[g(x,lv) for x in ks]; v='R' if lv=='REC' else 'v'
        elif t in(7,8): v='%d<%s>'%(t,','.join(g(x,lv) for x in ks))
        elif t==11: v=('%s<%s>'%('.'.join(strings[j] for j in st),','.join(g(x,lv) for x in ks))) if lv=='REC' else ('v<%s>'%','.join(g(x,lv) for x in ks) if ks else 'v')
        else: v='m%d:%s:%s[%s]'%(t,'.'.join(map(str,ns)),'/'.join(strings[j] for j in st),','.join(g(x,lv) for x in ks))
        m[k]=v; return v
    names,out=[],[]
    for _ in range(r.u()):
        fl=r.u()
        if not fl&1: names=r.lst(r.u)
        filing=r.u(); key=r.h()
        if fl&2:
            if not fl&4: r.h()
            if r.lst(r.u): r.h()
            r.lst(r.u); r.lst(r.u); r.lst(r.u); r.u(); r.u(); r.raw(r.u())
        nm_='.'.join(strings[i] for i in names[:]) if len(names)==4 else '.'+strings[names[0]]
        out.append(('%d.%d'%key,nm_,g(filing,'REC'),g(filing,'SLOT'),S.show(strings,rows,filing)))
    return out
pay=S.entries('/tmp/ic/base/project')['state']; r=S.R(pay); r.u(); r.text(); idx=r.lst(lambda:(r.text(),r.u())); sp=[]
for h,n in idx: sp+=shapes(r.raw(n))
ids={};sym={}
for l in open(D+'/base/loop'):
    if l.startswith('key\t'): _,i,h=l.rstrip('\n').split('\t'); ids[h]=i
for l in open(D+'/base/loop.items'):
    if l.startswith('sym\t'): _,i,s=l.rstrip('\n').split('\t'); sym[i]=s
syms=lambda t:{l.split('\t')[2] for l in open(f'{D}/{t}/slices') if l.startswith('spec\t')}
B,E=syms('base'),syms('x12-e4'); H=[(x,sym[ids[x[0]]]) for x in sp if ids.get(x[0]) in sym and sym[ids[x[0]]] in B]; print('live specs',len(H))
F=frags(f'{D}/base/out.mlir'); PB=prep(load(F,[k for k in F if code(k)])); L,_=refine(PB,set(),None,60)
sz={k:sum(map(len,v[0])) for k,v in PB.items()}
for lab,c in (('REC',2),('SLOT',3)):
    g=collections.defaultdict(list)
    for x,s in H: g[(x[1],x[c])].append(s)
    bad=[v for v in g.values() if len({L.get(s,s) for s in v})>1]; badk={id(v) for v in bad}
    ren=[(x,s) for x,s in H if s not in E]; ok=sum(1 for x,s in ren if id(g[(x[1],x[c])]) not in badk)
    print(f'{lab}: distinct names {len(g)}; names whose specs differ in code {len(bad)} (holding {sum(map(len,bad))} specs); of {len(ren)} renamed by the record edit, unambiguous {ok}; specs that could be shared {sum(len(v)-1 for v in g.values() if id(v) not in badk)}')
    print('   differing:',collections.Counter(nm(v[0]) for v in bad).most_common(8))
