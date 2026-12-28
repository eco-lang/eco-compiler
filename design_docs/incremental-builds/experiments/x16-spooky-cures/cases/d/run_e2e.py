"""run_e2e.py TAG CURES [--every K]: run the reference MLIR of the 764 test programs (/tmp/fix/e2e/cur/*/o.mlir) with my eco-run and ECO_CURES=CURES,
and compare whole output with /tmp/fix/ref/cur.json. Same normalisation as /tmp/fix/e2e.py."""
import sys,os,re,json,subprocess,shutil,argparse
from concurrent.futures import ThreadPoolExecutor
a=argparse.ArgumentParser(); a.add_argument('tag'); a.add_argument('cures'); a.add_argument('--every',type=int,default=1); a.add_argument('--jobs',type=int,default=4); a.add_argument('--run',default='/tmp/fix/d/tree/build-native/runtime/src/codegen/eco-run'); a.add_argument('--env',default=''); a.add_argument('--args',default=''); a.add_argument('--only',default='')
a=a.parse_args(); B=json.load(open('/tmp/fix/ref/cur.json'))
def one(f):
    d=f.split('/')[3]; m=os.path.basename(f)[:-4]; s=f'/tmp/fix/e2e/cur/{d}-{m}'; w=f'/tmp/fix/d/e2e/{a.tag}/{d}-{m}'; os.makedirs(w,exist_ok=True)
    if B[f]['o'].startswith('COMPILE') or not os.path.exists(s+'/o.mlir'): return f,None
    env=dict(os.environ,ECO_HOME='/tmp/fix/d/eco-home',ECO_RUN_CRASH_REPORT='0',ECO_CURES=a.cures,**dict(x.split('=',1) for x in a.env.split() if x))
    try: r=subprocess.run([a.run,'--optimize','--no-cache','--jit-threads=2',*a.args.split(),s+'/o.mlir'],cwd=w,env=env,stdin=subprocess.DEVNULL,capture_output=True,timeout=90)
    except subprocess.TimeoutExpired: return f,'TIMEOUT'
    t=re.sub(r'(?s)=== GC Statistics ===.*','',r.stdout.decode(errors='replace'))+'\n'+re.sub(r'(?s)=== GC Statistics ===.*','',r.stderr.decode(errors='replace'))
    return f,'\n'.join(l for l in t.split('\n') if l.strip() and not re.match(r'\[(g|caf|eco-run)',l))+f'\nrc={r.returncode}'
F=sorted(B)[::a.every]
if a.only: F=[f for f in F if a.only in f]
with ThreadPoolExecutor(a.jobs) as ex: R=dict(ex.map(one,F))
ran=[f for f in F if R[f] is not None]
chk=lambda f,o:[c for c in re.findall(r'(?m)^\s*-- CHECK: (.*)$',open(f).read()) if c.strip() not in o]
dif=[f for f in ran if R[f]!=B[f]['o']]; bad=[f for f in ran if chk(f,R[f]) and not chk(f,B[f]['o'])]
json.dump(R,open(f'/tmp/fix/d/e2e/{a.tag}.json','w'))
print(f'{a.tag} [{a.cures}]: {len(F)} programs, {len(ran)} ran; output differs from reference: {len(dif)}; new CHECK failures: {len(bad)}')
for f in dif[:12]: print('---',f,'\n   ref:',B[f]['o'][-250:].replace('\n',' | '),'\n   got:',R[f][-250:].replace('\n',' | '))
