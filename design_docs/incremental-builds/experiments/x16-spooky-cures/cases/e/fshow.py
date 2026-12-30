"""fshow.py FILE.mlir regex : print matching functions (value numbers normalised)"""
import sys,re
sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; from iso import *
F=frags(sys.argv[1]); A=load(F,[k for k in F if code(k)])
for k,v in sorted(A.items()):
    if re.search(sys.argv[2],k): print('=====',k); print(v if len(sys.argv)<4 else '\n'.join(l for l in v.split('\n') if re.search(sys.argv[3],l)))
