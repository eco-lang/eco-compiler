"""fsp.py SEED GROUPS SIZE ADDS : function-level: same symbol, other text, when an unrelated module is added (packages included)"""
import sys; A=sys.argv; sys.argv=['grp','0','0','0','0','1']
exec(open('/tmp/rel/hunt/grp.py').read().replace('\nmain()\n','\n'))
import tdiff,difflib
P=pool(); names=sorted(P); seed,G,N,AD=map(int,A[1:5]); L=open(f'{H}/runs/fsp{seed}.jsonl','a')
def fn(ms,tag):
    d='/tmp/rel/hunt/wk/td-f%d%s'%(seed,tag); os.makedirs(d+'/src',exist_ok=True); open(d+'/elm.json','w').write(J); return tdiff.funcs(prog(P,ms),'f%d%s'%(seed,tag))
if __name__=='__main__':
    for g in range(G):
        r=random.Random(seed*77+g); ms=r.sample(names,N+AD); base,add=ms[:N],ms[N:]
        try: x=fn(base,'b')
        except AssertionError as e: print('fail',e); continue
        for q in add:
            try: y=fn(base+[q],'e')
            except AssertionError: continue
            ch=[k for k in x if k in y and x[k]!=y[k] and not k.startswith('Main_') and k not in('main','Elm_Kernel_x') and '_$_' in k and '__eco_type' not in k]
            L.write(json.dumps(dict(g=g,base=base,add=q,ch=ch))+'\n'); L.flush()
            if ch:
                k=ch[0]; print(g,base,'+',q,len(ch),ch[:3]); print('\n'.join('      '+l[:200] for l in list(difflib.unified_diff(x[k].split('\n'),y[k].split('\n'),'','',lineterm='',n=0))[3:9]),flush=True)
