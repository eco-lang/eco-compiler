import json,sys
for f in sys.argv[1].split(','):
  for l in open(f'/tmp/rel/hunt/runs/{f}.jsonl'):
    r=json.loads(l)
    if 'BUG' in r or 'EXC' in r or 'changed' in r: print('!!',f,r['i'],r['op'],r['desc'],(r.get('BUG')or'')[:60],(r.get('EXC')or'')[-100:],r.get('changed'))
    if 'U' in r:
        x=[x[:4] for k in ('S','U','F','M') for x in r[k] if (x[3] if k=='S' else x[1])=='NOPATH']; s=[tuple(x) for x in r['slices'] if x[2]=='NOPATH']
        if x or s: print('NOPATH',f,r['i'],r['op'],'|',r['desc'],'\n     ',x[:5],s[:4])
