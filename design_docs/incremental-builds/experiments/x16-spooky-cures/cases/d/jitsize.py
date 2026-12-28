"""jitsize.py CURES [ENV=V..]: units, objects and .text of every K-th test program at tier 0 (-O0), tier 1 (-O2)"""
import sys,os,re,json,subprocess,glob
from concurrent.futures import ThreadPoolExecutor
K=12; cures=sys.argv[1]; tag=(cures or 'none').replace(',','_')+''.join('_'+x.replace('=','') for x in sys.argv[2:])
P=sorted(glob.glob('/tmp/fix/e2e/cur/*/o.mlir'))[::K]; B='/tmp/fix/d/tree/build-native/runtime/src/codegen/eco-native-lower-check-1'
env=dict(os.environ,ECO_CURES=cures,**dict(x.split('=',1) for x in sys.argv[2:]))
def text(files):
    if not files: return 0
    o=subprocess.run(['size','-A',*files],capture_output=True,text=True).stdout
    return sum(int(l.split()[1]) for l in o.splitlines() if re.match(r'\.(text|ltext)',l))
def one(p):
    out='/tmp/fix/d/jit/'+tag+'/'+p.split('/')[-2]; os.makedirs(out,exist_ok=True)
    r=subprocess.run([B,p,'-O0','--out='+out,'--hot-all'],env=env,capture_output=True,text=True,stdin=subprocess.DEVNULL)
    if r.returncode: return p,None
    plan=open(out+'/plan.txt').read()
    u=glob.glob(out+'/unit-*.o'); h=glob.glob(out+'/hot-*.o')
    return p,dict(units=len(u),fns=sum(len(l.split(': ',1)[1].split()) for l in plan.splitlines() if l.startswith('unit ')),t0=text(u),t1=text(h),obj0=sum(map(os.path.getsize,u)),obj1=sum(map(os.path.getsize,h)))
with ThreadPoolExecutor(2) as ex: R=dict(ex.map(one,P))
bad=[p for p in R if R[p] is None]; S={k:sum(r[k] for r in R.values() if r) for k in ('units','fns','t0','t1','obj0','obj1')}
print(tag,len(P),'programs, failed',len(bad),S); json.dump(R,open(f'/tmp/fix/d/jit/{tag}.json','w'))
