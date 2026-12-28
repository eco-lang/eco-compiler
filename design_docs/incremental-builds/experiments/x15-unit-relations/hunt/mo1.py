"""every pool module in groups of 25, with and without an unused `aa : number -> number` in a module that comes first"""
import sys; A=sys.argv; sys.argv=['grp','0','0','0','0','1']
exec(open('/tmp/rel/hunt/grp.py').read().replace('\nmain()\n','\n'))
P=pool(); names=sorted(P); K='module AAaa exposing (..)\n\n\naa : number -> number\naa x =\n    x\n'
def g(i):
    ms=names[i*25:(i+1)*25]; d=f'{H}/wk/mo1-{i%3}'; m=prog(P,ms); rc,t=go(d,m)
    if rc: return i,'fails',t[-300:]
    a,fa=run(d+'/o.mlir'),frags(d+'/o.mlir'); m['AAaa']=K; m['Main']=m['Main'].replace('import Html\n','import Html\n'); rc,t=go(d,m); b,fb=run(d+'/o.mlir'),frags(d+'/o.mlir')
    return i,'units changed',[u for u in fa if fa[u]!=fb.get(u)],'output same',a==b,'' if a==b else [x for x in a.split('\n') if x not in b.split('\n')][:4]+['=>']+[x for x in b.split('\n') if x not in a.split('\n')][:4]
with ThreadPoolExecutor(3) as ex:
    for r in ex.map(g,range((len(names)+24)//25)): print(*r,flush=True)
