"""an.py FILE: the DUMP rows of a build"""
import sys,re,collections
R=collections.defaultdict(list)
for l in open(sys.argv[1],errors='replace').read().replace('\r','\n').split('\n'):
    if l.startswith('DUMP.'): c=l.split('\t'); R[c[0]].append(c[1:])
use=collections.Counter()
for t,n,k in R['DUMP.USE']: use[t]+=int(k)
usec=collections.Counter()
for t,n,k in R['DUMP.USE']: usec[(t,n)]+=int(k)
pre={r[0]:dict(name=r[1],kv=r[2]=='1',kvc=r[3]=='1',er=r[4]=='1',to=r[5],sh=r[6]) for r in R['DUMP.PRE']}
post={r[0]:dict(name=r[1],kv=r[2]=='1',kvf=r[3]=='1',null=r[4],tag=r[5],sh=r[6]) for r in R['DUMP.POST']}
if __name__=='__main__':
    print({k:len(v) for k,v in R.items()})
    ctor=lambda p:p['name']
    fields=lambda sh:[(x[:x.index('(')],[y for y in x[x.index('(')+1:-1].split(';') if y]) for x in sh.split('|') if x]
    wr={t:p for t,p in pre.items() if len(fields(p['sh']))==1 and len(fields(p['sh'])[0][1])==1}
    print('wrapper instances',len(wr),'erased',sum(p['er'] for p in wr.values()),'uses',sum(use[t] for t in wr),'erased uses',sum(use[t] for t,p in wr.items() if p['er']))
    print('not erased:'); [print('  ',use[t],'kvinst' if p['kv'] else 'kvctor' if p['kvc'] else '-',t[:200]) for t,p in sorted(wr.items(),key=lambda x:-use[x[0]]) if not p['er']]
    ucount=collections.Counter()
    for t,p in pre.items(): ucount[p['to']]+=use[t]
    nul=collections.Counter(); nulu=collections.Counter(); tg=collections.Counter(); tgu=collections.Counter()
    for t,p in post.items():
        nul[p['null']]+=1; nulu[p['null']]+=ucount[t]
        k=p['tag'].split(':')[0]+':'+(p['tag'].split(':')[1] if p['tag'].startswith('no') else ''); tg[k]+=1; tgu[k]+=ucount[t]
    print('nullable',nul,'uses',nulu); print('tagged',tg,'uses',tgu)
