"""cd.py CASE [regex] : text diff of a case of cases.py (entry A)"""
import sys; sys.path.insert(0,'/tmp/rel/hunt'); import cases,tdiff,hunt,difflib,re
c=cases.CASES[sys.argv[1]]; e=dict(c['mods'])
for m,a,b in c['edit']: e[m]=e[m].replace(a,b)
def fix(m): m=dict(m); m['Main']=m.pop('A').replace('port module A ','port module Main '); return m
x,y=tdiff.funcs(fix(c['mods']),'b'),tdiff.funcs(fix(e),'e'); rx=sys.argv[2] if len(sys.argv)>2 else '.'
for k in sorted(set(x)|set(y)):
    if re.search(rx,k) and x.get(k)!=y.get(k):
        if k not in x or k not in y: print('gone' if k in x else 'new',k); continue
        print('\n'.join([l[:300] for l in difflib.unified_diff(x[k].split('\n'),y[k].split('\n'),k,'',lineterm='',n=1)][:60]))
