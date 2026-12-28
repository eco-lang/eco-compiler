import sys; sys.path[:0]=['/tmp/rel/hunt']
import cases,hunt
from hunt import *
W=H+'/wk/bk'
for n in (20,40,60,80,100):
    k=f'{W}/k'; m=cases.bigc(n); m['Main']=m.pop('A').replace('module A','module Main'); write(k,m); clear(k); r,t=build(k,'o'); 
    if r: print(t[:600]); break
    u=C={}
    for s,(un,_,_) in rows(k+'/o.slices')[0].items(): C[un]=C.get(un,0)+1
    print(n,{q:v for q,v in C.items() if v>20})
