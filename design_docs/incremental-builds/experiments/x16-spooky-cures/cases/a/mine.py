"""mine.py VARIANT [prog..]: compile t/*.elm with the variant and with the unchanged compiler (both with repr.validate), run, compare outputs"""
import sys,os,re,glob,subprocess,shutil,hashlib
from concurrent.futures import ThreadPoolExecutor
v=sys.argv[1]; only=sys.argv[2:]; A='/tmp/fix/a'; boot='/tmp/ic/tree/build-native/runtime/src/codegen/eco-boot-native'
env=dict(os.environ,ECO_HOME='/tmp/fix/eco-home',ECO_RUN_CRASH_REPORT='0')
c1=lambda b:re.sub(r'(?s)=== GC Statistics ===.*','',b.decode(errors='replace'))
cl=lambda r:c1(r.stdout or b'')+'\n'+c1(r.stderr or b'')
def one(n,f):
    m=os.path.basename(f)[:-4]; w=f'{A}/run/{n}/{m}'; os.makedirs(w+'/src',exist_ok=True); shutil.copy('/work/test/elm/elm.json',w); shutil.copy(f,w+'/src')
    open(w+'/cfg.json','w').write('{"repr":{"validate":true},"inline":{"report":true}}')
    e='/tmp/ic/bin/eco-cur' if n=='cur' else f'/tmp/fix/v/{n}/eco'
    r=subprocess.run([e,'make','--optimize','--debug','--config','cfg.json','--output=o.mlir',f'src/{m}.elm'],cwd=w,env=env,stdin=subprocess.DEVNULL,capture_output=True,timeout=200)
    t=cl(r).replace('\r','\n'); rep='\n'.join(l for l in t.split('\n') if re.match('erase-|nullable-|tagged-',l)); open(w+'/compile.txt','w').write(t)
    if r.returncode: return 'COMPILE FAILS '+t[-900:],rep
    if m.startswith('P'):
        r=subprocess.run([boot,'o.mlir','-o','o.so'],cwd=w,stdin=subprocess.DEVNULL,capture_output=True,timeout=200)
        if r.returncode: return 'LINK FAILS '+cl(r)[-600:],rep
        cmd=['/tmp/rel/bug/host','./o.so']
    else: cmd=['/work/build/runtime/src/codegen/eco-run','--optimize','--no-cache','--jit-threads=2','o.mlir']
    try: r=subprocess.run(cmd,cwd=w,env=env,stdin=subprocess.DEVNULL,capture_output=True,timeout=40)
    except subprocess.TimeoutExpired as x: return 'TIMEOUT '+cl(x),rep
    return '\n'.join(l for l in cl(r).split('\n') if l.strip() and not re.match(r'\[(g|caf|eco-run)',l))+f'\nrc={r.returncode}',rep
F=[f for f in sorted(glob.glob(A+'/t/*.elm')) if not only or os.path.basename(f)[:-4] in only]
with ThreadPoolExecutor(3) as ex: R=list(ex.map(lambda x:one(*x),[(n,f) for f in F for n in dict.fromkeys(('cur',v))]))
R=dict(zip([(n,f) for f in F for n in dict.fromkeys(('cur',v))],R))
for f in F:
    a,b=R[('cur',f)],R[(v,f)]; print('==',os.path.basename(f),'SAME' if a[0]==b[0] else 'DIFFERENT',a[0][-6:].strip()); 
    if v=='cur' or a[0]!=b[0]: print('--cur\n',a[0][:3500]); 
    if a[0]!=b[0]: print('--new\n',b[0][:3500])
    print(a[1]); print(b[1] if v!='cur' else '')
