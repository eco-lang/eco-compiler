import sys; sys.path[:0]=['/tmp/rel/hunt']
import cases,hunt
from hunt import *
W=H+'/wk/bk'; k=f'{W}/k'
def cnt(p):
    C={}
    for s,(un,_,_) in rows(p+'/o.slices')[0].items(): C[un]=C.get(un,0)+1
    return {q:v for q,v in C.items() if 'List' in q}
prev=None
for n in range(33,42):
    m=cases.bigc(n); m['Main']=m.pop('A').replace('module A','module Main'); write(k,m); 
    if n==33: clear(k)
    r,t=build(k,'o'); c=cnt(k); g=[u for u,s in rows(k+'/o.slices')[1].items() if s!='hit']
    f=frags(k+'/o.mlir'); print(n,c,'units generated (warm from n-1):',[x for x in g if 'typedesc' not in x], 'Z changed',prev and prev['author/project:Z#0']!=f['author/project:Z#0'] ); prev=f
