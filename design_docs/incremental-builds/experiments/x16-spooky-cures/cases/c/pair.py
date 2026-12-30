"""pair.py OLD NEW: which functions of NEW have no equal (up to hashes) in OLD"""
import sys,re,collections
sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; from iso import *
A,B=[(lambda F:load(F,[k for k in F if code(k)]))(frags(p)) for p in sys.argv[1:3]]
mask=lambda s:re.sub(r'_\$_\d+(_\d+)?','_$_H',s)
ca={mask(v) for v in A.values()}; n=[k for k,v in B.items() if mask(v) not in ca]
print(len(A),len(B),'new bodies',len(n),collections.Counter(re.sub(r'_\$_.*','',k) for k in n).most_common(12))
