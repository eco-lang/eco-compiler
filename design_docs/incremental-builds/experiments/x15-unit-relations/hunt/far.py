import json,sys,collections as C
FAR={'NOPATH','IMPORTED','PACKAGE','indirect','importer'}
seen=C.Counter()
for f in sys.argv[1].split(','):
  for l in open(f'/tmp/rel/hunt/runs/{f}.jsonl'):
    r=json.loads(l)
    if 'U' not in r: continue
    new=C.Counter(); chg=C.Counter(); ex={}
    for s,u,d,c in r['slices']:
        if d in FAR:
            k=(d,'new' if c=='new' else 'chg '+c); chg[k]+=1; ex.setdefault(k,s.split('_$_')[0])
    gone=len([1 for x in r['Fgone'] if x[1] in FAR]); un=[(x[1],x[2]) for x in r['U'] if x[1] in FAR]; M=[x for x in r['M'] if x[1]!='self']; pool=[x[0] for x in r['F'] if x[1]=='POOL']
    if len(sys.argv)>2 and not any(q in str(chg)+str(un) for q in sys.argv[2].split('|')): continue
    if chg or un or M: print(f,r['i'],r['op'],'|',r['desc'][:95],'|',' '.join(f'{k[0][:4]}:{k[1]}x{v}({ex[k]})' for k,v in chg.items()),'| U',dict(C.Counter(f'{a[:4]}-{b}' for a,b in un)),'M',len(M))
