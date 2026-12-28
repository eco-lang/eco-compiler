import sys; sys.path.insert(0,'/tmp/rel/hunt'); import cases,hunt
from hunt import *
def cl(m,cfg=None,d=H+'/wk/var'):
    m=dict(m); 
    if 'A' in m: m['Main']=m.pop('A').replace('port module A ','port module Main ')
    write(d,m); clear(d); r,t=build(d,'o',None,cfg)
    if r: return None,t[t.find('\n-- '):][:500]
    return rows(d+'/o.slices'),frags(d+'/o.mlir')
def show(vs,spec):
    for n,m in vs:
        r,f=cl(m); 
        if r is None: print(n,'FAILS',f); continue
        print(n,{s.split('_$_')[0]:v[2]['c1'][:8] for s,v in r[0].items() if s.startswith(spec)})
