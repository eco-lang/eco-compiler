import json,os
from concurrent.futures import ThreadPoolExecutor
import importlib.util
spec=importlib.util.spec_from_file_location('rc','/tmp/jvm2/rc/scripts/rcmatch.py'); rc=importlib.util.module_from_spec(spec); spec.loader.exec_module(rc)
S=json.load(open('/tmp/jvm2/rc/shim.json'))
def work(r):
    src=open('/work/'+r['file']).read()
    runs=[x for x in rc.parse_runs(src) if x['emit']=='jit']
    ru=runs[0]
    env=dict(os.environ)
    for kv in ru['env']: k,v=kv.split('=',1); env[k]=v
    import subprocess
    try:
        p=subprocess.run([rc.ECOC,'/work/'+r['file'],'-emit=jit']+ru['args'],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=120,env=env)
        code,out=p.returncode,p.stdout.decode('utf-8','replace')
    except subprocess.TimeoutExpired: code,out='timeout',''
    tag=r['file'].replace('/','_')[:-5]
    open('/tmp/jvm2/rc/native/'+tag+'.txt','w').write(out)
    errs=[]
    for pf in ru['prefixes']:
        e=rc.verify(out,rc.directives(src,pf))
        if e: errs.append(e)
    jo=open('/tmp/jvm2/rc/shimout/'+tag+'.run.txt').read() if os.path.exists('/tmp/jvm2/rc/shimout/'+tag+'.run.txt') else None
    def norm(s): return [l for l in s.splitlines() if l.strip()]
    return {'file':r['file'],'native_rc':code,'native_match':not errs,'native_err':'; '.join(errs)[:200],'identical': jo is not None and norm(jo)==norm(out)}
L=[r for r in S if r['lower_rc']==0]
with ThreadPoolExecutor(4) as ex: rows=list(ex.map(work,L))
json.dump(rows,open('/tmp/jvm2/rc/native.json','w'),indent=1)
print(len(rows),'native match',sum(r['native_match'] for r in rows),'identical',sum(r['identical'] for r in rows))
for r in rows:
    if not r['native_match']: print('NATIVE-NOMATCH',r['file'],r['native_rc'],r['native_err'])
