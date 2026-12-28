import sys; src=open('/tmp/fix/a/an2.py').read().split("print('all custom")[0]; exec(src)
upre=collections.Counter()
for t,p in pre.items(): upre[p['to']]+=use[t]
sh={}
def cat(p):
    f=fields(p['sh']); 
    if len(f)==2 and sorted(len(x[1]) for x in f)==[0,1]: return [x[1][0] for x in f if x[1]][0]
    return None
C=collections.defaultdict(lambda:[0,0])
for t,p in post.items():
    y=cat(p)
    if y is None: continue
    k='nullable' if p['null']!='-' else 'raw payload' if y in 'IFC' else 'kernel' if p['kvf'] else 'meets'
    C[k][0]+=1; C[k][1]+=upre[t]
print('Maybe-shaped',dict(C))
C=collections.defaultdict(lambda:[0,0,0])
for t,p in pre.items():
    f=fields(p['sh'])
    if len(f)==1 and len(f[0][1])==1:
        k='erased' if p['er'] else 'kernel inst' if p['kv'] else 'kernel ctor only' if p['kvc'] else 'meets/cyclic'
        C[k][0]+=1; C[k][1]+=use[t]
print('wrappers',dict(C))
C=collections.defaultdict(lambda:[0,0])
for t,p in post.items():
    k=p['tag'].split(':'); k='tagged' if k[0]=='tagged' else ':'.join(k[:2]) if k[0]=='no' else '-'
    C[k][0]+=1; C[k][1]+=upre[t]
print('tagged',dict(C))
print('null words',collections.Counter(p['null'] for p in post.values()))
