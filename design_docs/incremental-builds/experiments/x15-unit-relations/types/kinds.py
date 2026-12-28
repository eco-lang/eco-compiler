"""What the real differences consist of: line-level diffs against the closest old function of the same source name."""
import pickle,sys,difflib,collections,re
sys.path.insert(0,'/tmp/rel/types'); from fragcmp import mask
tym=lambda x: re.sub(r"eco\.logical_(?:param|result)_types = \[[^\]]*\]","LT",x)
nm=lambda n:re.sub(r'_\$_\d+(_\d+)?','',n)
for t in sys.argv[1:]:
    left,pool=pickle.load(open(f'runs/left-{t}.pkl','rb')); old=collections.defaultdict(list); h=collections.Counter(); ex={}
    for n,k,v in pool: old[nm(n)].append(tym(mask(v)))
    for n,k,v in left:
        m=tym(mask(v)); c=old[nm(n)]
        if not c: h['new function']+=1; ex.setdefault('new function',n); continue
        a=min(c,key=lambda x:sum(p!=q for p,q in zip(x.split('\n'),m.split('\n')))+5*abs(x.count('\n')-m.count('\n')))
        d=[l for l in difflib.unified_diff(re.sub(r'%\d+','%',a).split('\n'),re.sub(r'%\d+','%',m).split('\n'),lineterm='',n=0) if l[:1] in '+-' and l[:3] not in('+++','---')]
        ops=tuple(sorted({re.search(r'"([\w.]+)"',l).group(1) for l in d if re.search(r'"([\w.]+)"',l)}))[:4]
        h[ops]+=1; ex.setdefault(ops,(n,d[:4]))
    print('==',t,len(left)); 
    for o,c in h.most_common(7): print('  ',c,o,'|',str(ex[o])[:420])
