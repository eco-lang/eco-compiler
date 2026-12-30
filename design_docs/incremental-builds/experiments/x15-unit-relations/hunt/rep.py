"""rep.py KEEPDIR : rebuild base/edit of a kept case in wk/rep/{w,k}, show diff and logs"""
import sys,json,difflib; sys.path.insert(0,'/tmp/rel/hunt'); import hunt
j=json.load(open(sys.argv[1]+'/mods.json')); b,e=j['base'],j['edit']
for m in sorted(set(b)|set(e)):
    if b.get(m)!=e.get(m): print('\n'.join(difflib.unified_diff(b.get(m,'').split('\n'),e.get(m,'').split('\n'),m,m,lineterm='',n=3)))
k='/tmp/rel/hunt/wk/rep'; hunt.write(k,e); hunt.clear(k); r,t=hunt.build(k,'o'); print(r,t[:3000] if r else ''); 
if not r: o=hunt.run(k+'/o.mlir'); print(o); print('same as elm:',hunt.elm('/tmp/rel/hunt/wk/repe',e)==o)
else: print('elm:',hunt.elm('/tmp/rel/hunt/wk/repe',e)[-200:])
