"""syms.py FILE.mlir: count worker suffixes, sizes; pickle functions"""
import sys,os,pickle,collections,re
sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; from iso import *
p=sys.argv[1]; pk=sys.argv[2]
F=frags(p); A=load(F,[k for k in F if code(k)]); pickle.dump(A,open(pk,'wb'))
c=collections.Counter(); s=collections.Counter()
for k,v in A.items():
    m=re.search(r'\$(sret|psplit|hashed)$',k.strip('"')); t=m.group(1) if m else ('hoist' if '_hoist_' in k else 'other'); c[t]+=1; s[t]+=len(v)
print(len(A),c,s)
