"""diffs.py SELF.mlir [n]: the functions that are 'other', by what differs"""
import sys,re,collections,difflib
sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; from iso import *
A,B=[(lambda F:load(F,[k for k in F if code(k)]))(frags(p)) for p in ('/tmp/ic/base/cold.mlir',sys.argv[1])]
mask=lambda s:re.sub(r'_\$_\d+(_\d+)?','_$_H',s); nm=lambda n:re.sub(r'_\$_\d+(_\d+)?','_$_H',n)
ca=collections.Counter(mask(v) for v in A.values()); cb=collections.Counter(mask(v) for v in B.values())
goneA=collections.defaultdict(list)
for k,v in A.items():
    if mask(v) not in cb: goneA[nm(k)].append(v)
kinds=collections.Counter(); ex={}
norm=lambda s:re.sub(r'%\w+','%v',re.sub(r'loc\(.*?\)','',mask(s)))
for k,v in B.items():
    if mask(v) in ca: continue
    best=None
    for a in goneA.get(nm(k),[]):
        d=[l for l in difflib.unified_diff(norm(a).split('\n'),norm(v).split('\n'),lineterm='',n=0) if l[:1] in '+-' and l[:3] not in('+++','---')]
        if best is None or len(d)<len(best): best=d
    if best is None: kinds['no partner']+=1; ex.setdefault('no partner',[]).append((k,[])); continue
    def at(l): return tuple(sorted(set(re.findall(r'_call_kind = "(\w+)"|(_stage_hint)|"(eco\.\w+(?:\.\w+)?)"',l))))
    kk=' | '.join(sorted({l[0]+','.join(''.join(x) for x in at(l)) for l in best}))[:200]; kinds[kk]+=1; ex.setdefault(kk,[]).append((k,best))
for k,n in kinds.most_common(int(sys.argv[2]) if len(sys.argv)>2 else 14):
    print(n,k); e=ex[k][0]; print('     e.g.',e[0]); [print('        ',l[:260]) for l in e[1][:4]]
only=collections.Counter(re.sub(r'_\$_.*','',k) for k,v in A.items() if mask(v) not in cb); print('old functions without equal:',sum(only.values()),only.most_common(8))
na=collections.Counter(re.sub(r'_\$_.*','',k) for k in A); nb=collections.Counter(re.sub(r'_\$_.*','',k) for k in B); d=na-nb; e=nb-na
print('fewer instances:',sum(d.values()),d.most_common(12)); print('more instances:',sum(e.values()),e.most_common(8))
