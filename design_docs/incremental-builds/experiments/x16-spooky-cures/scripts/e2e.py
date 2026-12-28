"""e2e.py NAME [--dirs elm,elm-core] [--every K] [--jobs 5]: compile and run the repository's test programs with /tmp/fix/v/NAME/eco (NAME 'cur' = the
unchanged compiler), check their CHECK lines, and compare the whole output with the unchanged compiler's (kept in /tmp/fix/ref)."""
import sys,os,re,json,subprocess,shutil,glob,argparse,hashlib
from concurrent.futures import ThreadPoolExecutor
import resource; resource.setrlimit(resource.RLIMIT_CORE,(0,0))  # no crash dumps
a=argparse.ArgumentParser(); a.add_argument('name'); a.add_argument('--dirs',default='elm,elm-core'); a.add_argument('--every',type=int,default=1); a.add_argument('--jobs',type=int,default=5); a.add_argument('--run',default='/work/build/runtime/src/codegen/eco-run'); a=a.parse_args()
eco=lambda n:'/tmp/ic/bin/eco-cur' if n=='cur' else f'/tmp/fix/v/{n}/eco'
def one(n,d,f):
    m=os.path.basename(f)[:-4]; w=f'/tmp/fix/e2e/{n}/{d}-{m}'; os.makedirs(w+'/src',exist_ok=True); shutil.copy(f'/work/test/{d}/elm.json',w); shutil.copy(f,w+'/src')
    for x in glob.glob(f'/work/test/{d}/src/**/*.elm',recursive=True):
        r=os.path.relpath(x,f'/work/test/{d}/src')
        if not r.endswith('Test.elm'): os.makedirs(os.path.dirname(f'{w}/src/{r}'),exist_ok=True); shutil.copy(x,f'{w}/src/{r}')
    env=dict(os.environ,ECO_HOME=f'/tmp/fix/eco-home',ECO_RUN_CRASH_REPORT='0')
    try:
        r=subprocess.run([eco(n),'make','--optimize','--debug','--output=o.mlir',f'src/{m}.elm'],cwd=w,env=env,stdin=subprocess.DEVNULL,capture_output=True,timeout=100)
        if r.returncode: return dict(o='COMPILE '+re.sub(r'(?s)=== GC.*','',(r.stdout+r.stderr).decode(errors='replace').replace('\r','\n'))[-600:],h='')
        r=subprocess.run([a.run,'--optimize','--no-cache','--jit-threads=2','o.mlir'],cwd=w,env=env,stdin=subprocess.DEVNULL,capture_output=True,timeout=60)
    except subprocess.TimeoutExpired: return dict(o='TIMEOUT',h='')
    t=re.sub(r'(?s)=== GC Statistics ===.*','',r.stdout.decode(errors='replace'))+'\n'+re.sub(r'(?s)=== GC Statistics ===.*','',r.stderr.decode(errors='replace')); h=hashlib.md5(open(w+'/o.mlir','rb').read()).hexdigest()
    return dict(o='\n'.join(l for l in t.split('\n') if l.strip() and not re.match(r'\[(g|caf|eco-run)',l))+f'\nrc={r.returncode}',h=h)
F=[(d,f) for d in a.dirs.split(',') for f in sorted(glob.glob(f'/work/test/{d}/src/*Test.elm'))][::a.every]
def res(n):
    p=f'/tmp/fix/ref/{n}.json'; old=json.load(open(p)) if n=='cur' and os.path.exists(p) else {}
    todo=[x for x in F if x[1] not in old]
    with ThreadPoolExecutor(a.jobs) as ex: old.update(zip((x[1] for x in todo),ex.map(lambda x:one(n,*x),todo)))
    json.dump(old,open(p,'w')); return old
B=res('cur'); R=B if a.name=='cur' else res(a.name)
def checks(f,o): return [c for c in re.findall(r'(?m)^\s*-- CHECK: (.*)$',open(f).read()) if c.strip() not in o]
bad=[f for _,f in F if checks(f,R[f]['o'])]; badb=[f for _,f in F if checks(f,B[f]['o'])]; dif=[f for _,f in F if R[f]['o']!=B[f]['o']]
print(f'{a.name}: {len(F)} programs; CHECK fails {len(bad)} (unchanged compiler: {len(badb)}); output differs from unchanged: {len(dif)}; MLIR differs: {sum(R[f]["h"]!=B[f]["h"] for _,f in F)}')
for f in sorted(set(bad)-set(badb))[:10]+[x for x in dif if x not in bad][:5]: print('---',f,'\n',R[f]['o'][-400:])
