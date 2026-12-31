#!/usr/bin/env python3
"""comments.py <eco>: edits of positions only, before, between and after the real edit of each holes/plain program, in one chain with write-back.
p1: comments and blank lines in every module -> must end at check 1; p2: the edit on top; p3: more comments -> must end at check 1;
p4: the edit undone, comments kept; p5: comments removed too -> must end at check 1. Each against a full build of the same source."""
import sys,os,shutil,re,json
import runs
from concurrent.futures import ThreadPoolExecutor
E=sys.argv[1]
def shift(s,k):
    # a comment block before each top-level definition or annotation that follows an empty line pair, and blank lines at the end
    return re.sub(r'\n\n\n(?=[a-z]\w* )',lambda m:'\n\n\n-- c%d\n%s\n\n'%(k,'-- more\n'*k),s)+'\n'*k
def one(a):
    n,src,c=a; d=f'{runs.D}/small/comments/{n}'; shutil.rmtree(d,ignore_errors=True); shutil.copytree(src,d,ignore=shutil.ignore_patterns('eco-stuff'))
    files={f:open(f'{d}/src/{f}').read() for f in os.listdir(d+'/src') if f.endswith('.elm')}
    edited=dict(files)
    for f,x,y in c['edit']: edited[f]=edited[f].replace(x,y)
    b=runs.build(E,d,'base','base'); out=[]
    if b[0]: return n,['BASE']
    shutil.copytree(d+'/eco-stuff',d+'/stuff0')
    def put(fs): [open(f'{d}/src/{f}','w').write(s) for f,s in fs.items()]
    for st,fs,k,end in (('p1',files,1,True),('p2',edited,1,False),('p3',edited,3,True),('p4',files,3,False),('p5',files,0,True)):
        put({f:(shift(s,k) if k else s) for f,s in fs.items()})
        w=runs.build(E,d,st,'wb'); shutil.move(d+'/eco-stuff',d+'/w'); shutil.copytree(d+'/stuff0',d+'/eco-stuff')
        f=runs.build(E,d,'f'+st,'full'); shutil.rmtree(d+'/eco-stuff'); shutil.move(d+'/w',d+'/eco-stuff')
        v=runs.judge(w,f[1]); out.append(st+':'+v+('' if ('end1' in v)==end else '!'))
    return n,out
os.environ['LOAD']='196'; runs.MODES['wb']=(196,1,196,15)
with ThreadPoolExecutor(int(os.environ.get('J','4'))) as ex:
    os.environ['SET']=os.environ.get('SET','holes'); t={}
    for n,o in ex.map(one,runs.cases()):
        print(n,*o,flush=True)
        for v in o: t[v]=t.get(v,0)+1
    print('TOTAL',t)
