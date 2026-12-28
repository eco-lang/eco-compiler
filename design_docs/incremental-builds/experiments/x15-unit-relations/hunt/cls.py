"""frequency of mechanisms over all runs with full records"""
import sys,json,collections as C; sys.path.insert(0,'/tmp/rel/hunt'); import hunt,gen
E=C.Counter(); U=C.Counter(); same=C.Counter(); n=0; ex={}; anyfar=0; tot=C.Counter(); opsfar=C.Counter()
for f in sys.argv[1].split(','):
    for l in open(f'{hunt.H}/runs/{f}.jsonl'):
        r=json.loads(l)
        if 'U' not in r: continue
        n+=1; nw=C.defaultdict(set); go=C.defaultdict(set)
        for a,b in r.get('Snew',[]): nw[a].add(b)
        for a,b in r.get('Sgone',[]): go[a].add(b)
        by=C.defaultdict(list)
        for s,u,d,c in r['slices']: by[u].append((s.rsplit('_$_',1)[0].replace('_','.'),c))
        for s,u,d in r.get('slgone',[]): by[u].append((s.rsplit('_$_',1)[0].replace('_','.'),'gone'))
        norm=lambda D:{k.replace('_','.'):v for k,v in D.items()}; nw,go=norm(nw),norm(go)
        tags=set(); far=False
        for u,d,st in r['U']:
            tot[(d if d in('self','importer','indirect','POOL') else 'other',st)]+=1
            if d in('self','importer','POOL'): 
                if d=='POOL': tags.add('pool:'+u.split('#')[0])
                if d=='importer': tags.add('importer '+st)
                continue
            far=True; g=set()
            for s,c in by.get(u,[('','no slice change')]):
                if c=='new': g.add('instance renamed (same type, other lambdas/key)' if nw.get(s,set())&go.get(s,set()) else 'instance at changed type' if go.get(s) else 'instance new')
                elif c=='gone': 
                    if s not in nw: g.add('instance gone')
                elif st!='same': g.add('existing spec: '+('names/facts of callee (c4,c5)' if 'c1' not in c else 'node changed (c1)'))
            if st=='same': g={'digest only, fragment identical'}
            for x in g or {'other'}: U[(x,d)]+=1; tags.add(x); ex.setdefault(x,[]).append((f,r['i'],r['op'],u))
        for t in tags: E[t]+=1
        anyfar+=far; opsfar[(r['op'],far)]+=1
print('edits built',n,'| with a unit generated outside the edited modules and their direct importers (pools not counted):',anyfar)
gen_=sum(tot.values()); print('units generated',gen_,'identical',sum(v for k,v in tot.items() if k[1]=='same'),dict(tot))
for k,v in E.most_common(): print(f'{v:5d} {100*v/n:5.1f}%  {k}   e.g.',ex.get(k,[''])[len(ex.get(k,['']))//2])
print({k:v for k,v in U.items()})
