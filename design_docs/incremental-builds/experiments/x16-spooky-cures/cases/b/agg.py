import json,re,sys,collections
O=json.load(open(sys.argv[1])); C=collections.Counter(); P=collections.defaultdict(list)
for m,t in O.items():
    if 'lss globalopt' not in t: C['noline']+=1; P['noline'].append((m,t[:80])); continue
    g=re.search(r'lss globalopt: (.*)',t).group(1)
    for k,v in re.findall(r'(\w+)=(\d+)',g):
        C[k]+=int(v)
        if int(v): P[k].append((int(v),m))
    d=re.search(r'devirtPost\(fn/ctor/noSpec/ambiguous\)=(\d+)/(\d+)/(\d+)/(\d+)',g)
    for k,v in zip(('dp.fn','dp.ctor','dp.noSpec','dp.ambig'),d.groups()):
        C[k]+=int(v)
        if int(v): P[k].append((int(v),m))
    for k,v in re.findall(r'(tied|mergedSpecs|mergeBodiesDiffer|mergeTies|lambdaDupOwners|tieChoice|tieEqual)=(\d+)',t):
        C[k]+=int(v)
        if int(v): P[k].append((int(v),m))
print(len(O),dict(C))
for k in ('tied','mergedSpecs','mergeBodiesDiffer','mergeTies','stampedPapGlobal','dp.fn','dp.ctor','dp.ambig','dp.noSpec','declinedBlocked','declinedAbiMismatch','stampedPapPrefix','stampedStaged','noline'): print(k,len(P[k]),sorted(P[k],reverse=True)[:6])
