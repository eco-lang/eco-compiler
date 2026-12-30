import json,sys,collections as C
rs=[]
for f in sys.argv[1].split(','): rs+=[dict(json.loads(l),run=f) for l in open(f'/tmp/rel/hunt/runs/{f}.jsonl')]
mode=sys.argv[2] if len(sys.argv)>2 else 'sum'
ok=[r for r in rs if 'fail' not in r and 'EXC' not in r]
FAR={'NOPATH','IMPORTED','PACKAGE','indirect'}
if mode=='sum':
    print(len(rs),'edits',len(ok),'built; bugs',sum('BUG' in r for r in rs),'EXC',sum('EXC' in r for r in rs),'output unchanged',sum(r['eb'] for r in ok))
    for k in 'MSUF':
        h=C.Counter(); e=C.Counter()
        for r in ok:
            for d in {x[3] if k=='S' else x[1] for x in r[k]}: e[d]+=1
            for x in r[k]: h[x[3] if k=='S' else x[1]]+=1
        print(k,'items',dict(h),'| edits with',dict(e))
    print('slices',dict(C.Counter(x[2] for r in ok for x in r['slices'])))
    print('U state',dict(C.Counter((x[1],x[2]) for r in ok for x in r['U'])))
    fail=C.Counter(r['op'] for r in rs if 'fail' in r); print('fails',dict(fail))
if mode=='far':
    for r in ok:
        a=[('U',*x) for x in r['U'] if x[1] in FAR]; b=[('F',*x) for x in r['F'] if x[1] in FAR]; s=[x for x in r['slices'] if x[2] in FAR]; t=[(x[0],x[2],x[3]) for x in r['S'] if x[3] in FAR]; m=[x for x in r['M'] if x[1] in FAR]
        if a or s or t or m:
            print(r['run'],r['i'],r['op'],'|',r['desc']); 
            if m: print('   M',m)
            for x in t[:6]: print('   S',x)
            for x in s[:8]: print('   slice',x)
            for x in a[:8]: print('  ',x)
