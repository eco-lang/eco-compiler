import sys,re,collections
exec(open('/tmp/fix/a/an.py').read().split("if __name__")[0])
fields=lambda sh:[(x[:x.index('(')],[y for y in x[x.index('(')+1:-1].split(';') if y]) for x in sh.split('|') if x]
def tc(t):
    m=re.match(r'X(\S+ \S+) (\S+) ([\w.]+)',t); return m.group(2)+'.'+m.group(3) if m else t[:40]
print('all custom instances',len(pre),'construction sites',sum(use.values()))
W=collections.defaultdict(lambda:[0,0,0,0])
for t,p in pre.items():
    f=fields(p['sh'])
    if len(f)==1 and len(f[0][1])==1:
        w=W[tc(t),'kv' if p['kvc'] else '-']; w[0]+=1; w[1]+=use[t]; w[2]+=p['er']; w[3]+=p['kv']
print('WRAPPERS not (fully) erased: type, instances, sites, erased inst, kv inst')
for k,w in sorted(W.items(),key=lambda x:-x[1][1]):
    if w[2]<w[0]: print('  ',k,w)
upre=collections.Counter()
for t,p in pre.items(): upre[p['to']]+=use[t]
# nullable-shaped
adm=0
print('NULLABLE-shaped, not nullable, admissible payload guess; kv final:')
R0=[]
for t,p in post.items():
    f=fields(p['sh'])
    if len(f)==2 and sorted(len(x[1]) for x in f)==[0,1]:
        pay=[x[1][0] for x in f if x[1]][0]
        R0.append((t,p,pay))
nn=[(t,p,y) for t,p,y in R0 if p['null']=='-' and y not in('I','F','C')]
print(' shaped',len(R0),'nullable',sum(p['null']!='-' for _,p,_ in R0),'not nullable, boxed payload',len(nn))
for t,p,y in sorted(nn,key=lambda x:-upre[x[0]])[:60]: print('   ',upre[t],'kv' if p['kvf'] else 'meets' ,t[:170])
np=[(t,p) for t,p in post.items() if p['tag'].startswith('no:nullable-payload')]
print('nullable-payload',len(np),'sites',sum(upre[t] for t,_ in np)); 
for t,p in sorted(np,key=lambda x:-upre[x[0]])[:15]: print('   ',upre[t],t[:120])
for k in ('no:meets','no:kernel-visible'):
    np=[(t,p) for t,p in post.items() if p['tag'].startswith(k)]
    print(k,len(np),'sites',sum(upre[t] for t,_ in np)); 
    for t,p in sorted(np,key=lambda x:-upre[x[0]])[:8]: print('   ',upre[t],t[:150])
S=collections.Counter()
for a,b,root,via,site,spec,n in R['DUMP.MEET']:
    S[re.sub(r'\d+','N',site) if via=='-' else 'kernel alias '+via[:20]]+=int(n)
print('MEET sites',S.most_common(20))
