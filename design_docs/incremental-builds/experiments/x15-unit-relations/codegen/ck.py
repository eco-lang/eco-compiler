import sys; sys.path.insert(0,'/tmp/rel/codegen'); sys.argv=['x','x']
from names import *
b=h.frags('/tmp/ic/scale/dumps/base/out.mlir'); ks=[k for k in b if k[2]][::12]
t=[text(b[k],'c%d'%i) for i,k in enumerate(ks)]; j='\n'.join(t)
print('fragments',len(ks),'functions',j.count('sym_name'),'_closure_kind',j.count('_closure_kind'),'_fast_evaluator',j.count('_fast_evaluator'),'constructor =',j.count('constructor = "'),'custom: logical',len(re.findall(r'"(custom|record):',j)))
