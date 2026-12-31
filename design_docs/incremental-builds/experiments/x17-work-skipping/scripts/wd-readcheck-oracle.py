"""oracle.py <base dir> <edit dir>: compares, for every spec and pass, the logged questions and answers of two builds with
the pass's result. A dir has cur.n0 n1 n2 n4 items results2 slices and ask.log (all may be .gz)."""
import array,gzip,re,sys,os,collections,pickle
STAGE={'R':('n0','n1'),'I':('n1','n2'),'G':('n2','n4')}
GROUP={'R':'R','I':'I','K':'I','G':'G','A':'G','H':'G','L':'L','X':'X','W':'G'}
def op(p): return gzip.open(p+'.gz','rt',errors='replace') if os.path.exists(p+'.gz') else open(p,errors='replace')
LAM=not os.environ.get('NOLAM')
class B: pass
def load(d):
    b=B(); nm={}; lam={}; b.refs={'n1':{},'n2':{}}; b.n={}; b.n4h={}; b.mod={}
    for f in('n0','n1','n2','n4'):
        t=b.n[f]={}
        for l in op(f'{d}/cur.{f}'):
            r=l.rstrip('\n').split('\t')
            if r[0]=='lambda': lam[int(r[1])]=r[2]
            if r[0]!='node': continue
            i=int(r[2]); nm[i]=r[3]
            if f=='n4': b.n4h[r[3]]=r[6]
            b.mod[r[3]]=r[4]
            if f in b.refs: b.refs[f][r[3]]=array.array('i',[int(x) for x in r[8].split(',') if x])
            t[r[3]]=(r[5],r[9]) if f in('n0','n1','n2') else (r[5],)
    mem={}; fe=[]; b.hold={}
    for l in op(f'{d}/cur.results2'):
        r=l.rstrip('\n').split('\t')
        if r[0]=='member': mem[r[1]]=r[4] if r[4]!='-' else 'nohash'
        elif r[0]=='feeds' and (r[2] or r[3]): fe.append((nm.get(int(r[1])),{x.split(':')[0] for x in (r[2]+','+r[3]).split(',') if x}))
    for s,ms in fe:
        for m in ms: b.hold.setdefault('m'+mem.get(m,'?'),[]).append(s)
    typ={}; b.types={}; ty={}
    for l in op(f'{d}/cur.items'):
        r=l.rstrip('\n').split('\t')
        if r[0]=='mem' and r[1] not in mem: mem[r[1]]=r[2]
        elif r[0]=='type': typ[r[1]]=(r[2][:16],r[4][:16])
        elif r[0]=='item': ty[nm.get(int(r[1]))]=r[3]
    b.types={s:tuple(sorted(typ[x] for x in v.split(',') if x)) for s,v in ty.items()}
    b.slice={}; ent=[]
    for l in op(f'{d}/cur.slices'):
        r=l.rstrip('\n').split('\t')
        if r[0]=='spec': b.slice[r[2]]=tuple(r[4:10])
        elif r[0]=='entry': nm[int(r[1])]=r[2]; ent.append(r)
    b.entry={r[2]:(r[3],r[5],frozenset(nm[int(x)] for x in (r[7]+','+r[4]).split(',') if x and int(x) in nm)-{r[2]}) for r in ent}
    n1=b.n['n1']
    def sub(m):
        k,v=m[1],m[2]
        if k=='@': return nm.get(int(v),'?spec')
        if k=='%': return 'm'+mem.get(v,'?'+v)
        if k=='^': return 'L:'+(lam.get(int(v),'?') if LAM else '')
        s=nm.get(int(v)); return 'body:'+'/'.join(n1.get(s,('?',)))
    pat=re.compile(r'(?<![\w.$])([@%&^])(\d+)'); b.ask={g:{} for g in 'RIGLX'}; b.stat=collections.Counter(); b.nlog=0; cur=None; memo={}
    b.deps={g:{} for g in 'RIGLX'}; b.bytes=0
    for l in op(f'{d}/ask.log'):
        if not l.startswith('ASK: "'): continue
        x=l[6:-2]; b.nlog+=1; b.bytes+=len(l)
        if x.startswith('S '):
            _,p,i=x.split(' '); cur=b.ask[GROUP[p]].setdefault(nm.get(int(i),'?'+i),[]); cd=b.deps[GROUP[p]].setdefault(nm.get(int(i),'?'+i),set()); continue
        y=memo.get(x)
        if y is None:
            q=pat.sub(sub,x); k=q.split(' ')
            n=3 if False else 2
            y=memo[x]=(sys.intern(' '.join(k[:n])),sys.intern(' '.join(k[n:])),[nm.get(int(v)) for c,v in pat.findall(x) if c in '@&'],k[0])
        b.stat[y[3]]+=1
        if y[3]=='G.caf' and y[1]=='ABSENT': continue
        if cur is not None: cur.append(y[:2]); cd.update(y[2])
    b.nm=nm
    b.distinct=collections.Counter(v[3] for v in memo.values())
    return b
def cached(d):
    p=d+'/b.pickle'
    if os.path.exists(p): return pickle.load(open(p,'rb'))
    b=load(d); pickle.dump(b,open(p,'wb'),4); return b
def rows(a,b):
    "code generation tables: the row of a spec moved, though its final node, the entries of all specs it names and what was asked for its callback did not"
    bad=[];n=0
    for s,(h,i,refs) in b.entry.items():
        o=a.entry.get(s)
        if not o or a.n4h.get(s)!=b.n4h.get(s): continue
        n+=1
        if o[0]!=h and o[2]==refs and all(a.entry.get(x,(0,))[0]==b.entry.get(x,(1,))[0] for x in refs) and list(a.ask['L'].get(s,()))==list(b.ask['L'].get(s,())): bad.append(s)
    return n,bad
KINDS=['R.type','R.ctorSpec','I.body','I.loop','I.arity','K.ctor','G.callee','G.signature','G.caf','G.index','G.resolve','G.members','G.origin','G.match','G.papmatch','H.ctor','H.bytesSpecs','H.debugFree','fixed','symbol']
def cut_(l,d):
    if d=='fixed': return [(q,a.replace(':fixed','').replace(':free','')) for q,a in l]
    if d=='symbol': return [(q,a.split(' L:')[0]) for q,a in l]
    return [x for x in l if x[0].split(' ')[0]!=d]
def ablate(a,b):
    r={}
    for k in KINDS:
        c=compare(a,b,out=lambda *x:None,drop=k); n=sum(len(c[p]['miss']) for p in 'RIG')
        if n: r[k]=n
    return r
def slices(a,b):
    "slice columns that moved though final node, own row and rows of all named specs did not; and specs pruned in only one build"
    n=0; mv=collections.defaultdict(list)
    for s,x in b.slice.items():
        y=a.slice.get(s); e=b.entry.get(s); f=a.entry.get(s)
        if not y or not e or not f or a.n4h.get(s)!=b.n4h.get(s) or e!=f or any(a.entry.get(q,(0,))[0]!=b.entry.get(q,(1,))[0] for q in e[2]): continue
        n+=1
        for i,(u,v) in enumerate(zip(x,y)):
            if u!=v: mv['c%d'%(i+1)].append(s)
    pr=[s for s in b.n['n2'] if a.n['n2'].get(s)==b.n['n2'][s] and (s in a.n['n4'])!=(s in b.n['n4'])]
    return n,dict(mv),pr
def compare(a,b,show=8,out=print,drop=()):
    res={}
    for p,(i,o) in STAGE.items():
        A,Bn=a.n[i],b.n[i]; same=[s for s in Bn if A.get(s)==Bn[s]]
        chg={s for s in set(A)|set(Bn) if A.get(s)!=Bn.get(s)}|{s for s in set(a.n['n1'])|set(b.n['n1']) if a.n['n1'].get(s)!=b.n['n1'].get(s)}
        miss=[];steer=[];ww=collections.Counter();waste=0;hit=0;cut=0;why=collections.Counter()
        for s in same:
            qa,qb=list(a.ask[p].get(s,())),list(b.ask[p].get(s,()))
            if drop: qa,qb=cut_(qa,drop),cut_(qb,drop)
            moved=qa!=qb
            if p=='R': moved=moved or (drop!='R.type' and a.types.get(s)!=b.types.get(s))
            ra,rb=a.n[o].get(s),b.n[o].get(s)
            if p=='G' and (ra is None or rb is None):      # dropped by the prune: not this pass's doing
                continue
            diff=ra!=rb; tmoved=p=='R' and drop!='R.type' and a.types.get(s)!=b.types.get(s); first=None
            # a store knows the questions of the old build only: the first difference must be an answer
            if qa!=qb:
                for x,y in zip(qa,qb):
                    if x!=y:
                        first=x[0].split(' ')[0] if x[0]==y[0] else '?'+x[0].split(' ')[0]+'>'+y[0].split(' ')[0]; w=(s,x,y); break
                else: first='?length'; w=(s,len(qa),len(qb))
                if '>G.caf' in first or '?G.caf' in first: first='G.caf'      # an ABSENT answer is not kept in the log
                why[first]+=1
                if first[0]=='?' and not tmoved: steer.append(w)
            found=tmoved or (first is not None and first[0]!='?')
            if diff and not found: miss.append(s)
            elif diff: hit+=1
            elif found: waste+=1; ww[first or 'R.type']+=1
            elif a.deps[p].get(s,frozenset())&chg: cut+=1
        res[p]=dict(wastewhy=dict(ww),changed_in=len([s for s in Bn if A.get(s)!=Bn[s]]),same=len(same),rightly=hit,waste=waste,cutoff=cut,miss=miss,steer=steer,why=dict(why))
        out(f"  {p}: input changed {res[p]['changed_in']}, same {len(same)}; answers moved: result differs {hit}, same {waste}; read a changed spec, no answer moved {cut}; MISSED {len(miss)} {miss[:show]}; STEERED {len(steer)} {steer[:3]}; first moved: {dict(why)}")
    n,bad=rows(a,b); res['C']=dict(same=n,miss=bad); out(f'  C: same {n}, MISSED {len(bad)} {bad[:show]}')
    return res
if __name__=='__main__':
    a,b=cached(sys.argv[1]),cached(sys.argv[2]); compare(a,b)
    print({k:(v,a.distinct[k]) for k,v in a.stat.items()},a.nlog,a.bytes)
