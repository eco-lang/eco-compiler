"""text diff between two variants: vd(mods1, mods2, regex)"""
import sys,re,difflib; sys.path.insert(0,'/tmp/rel/hunt'); import tdiff
def fix(m):
    m=dict(m)
    if 'A' in m: m['Main']=m.pop('A').replace('port module A ','port module Main ')
    return m
def vd(a,b,rx,cut=280,lim=60):
    x,y=tdiff.funcs(fix(a),'b'),tdiff.funcs(fix(b),'e')
    for k in sorted(set(x)|set(y)):
        if re.search(rx,k) and x.get(k)!=y.get(k):
            if k not in x or k not in y: print('gone' if k in x else 'new',k); continue
            print('\n'.join([l[:cut] for l in difflib.unified_diff(x[k].split('\n'),y[k].split('\n'),k,'',lineterm='',n=1)][:lim]))
