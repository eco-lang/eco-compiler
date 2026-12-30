import sys; sys.path[:0]=['/tmp/rel','/tmp/rel/codegen']
import cases, cases3, cases2
CASES={k+'_dev':dict(c[k],flags=[]) for c,k in ((cases.CASES,'single2multi'),(cases.CASES,'multi_add'),(cases3.CASES,'psplit_lost2'),(cases2.CASES,'const_thunk'))}
