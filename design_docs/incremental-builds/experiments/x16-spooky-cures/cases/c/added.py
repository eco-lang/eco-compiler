import sys,re,collections
sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; from iso import *
A,B=[(lambda F:load(F,[k for k in F if code(k)]))(frags(p)) for p in ('/tmp/ic/base/cold.mlir',sys.argv[1])]
nm=lambda k:re.sub(r'_\$_.*','',k)
d=collections.Counter(map(nm,B)); d.subtract(collections.Counter(map(nm,A)))
print({k:v for k,v in d.items() if v})
