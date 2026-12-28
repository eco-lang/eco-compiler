"""gdiff.py P Q [regex] : is unit P changed by adding Q? text diff"""
import sys; sys.argv,a=['grp','0','0','0','0','1'],sys.argv
exec(open('/tmp/rel/hunt/grp.py').read().replace('\nmain()\n','\n'))
import tdiff,difflib
P_=pool(); hunt.shutil.copy
def fn(ms,tag):
    d='/tmp/rel/hunt/wk/td-g'+tag; os.makedirs(d+'/src',exist_ok=True); open(d+'/elm.json','w').write(J); return tdiff.funcs(prog(P_,ms),'g'+tag)
base=a[1].split(','); q=a[2].split(','); x,y=fn(base,'b'),fn(base+q,'e'); rx=a[3] if len(a)>3 else '|'.join(m for m in base)
for k in sorted(set(x)|set(y)):
    if re.search(rx,k) and x.get(k)!=y.get(k):
        if k not in x or k not in y: print('gone' if k in x else 'new',k); continue
        print('\n'.join([l[:250] for l in difflib.unified_diff(x[k].split('\n'),y[k].split('\n'),k,'',lineterm='',n=1)][:40]))
