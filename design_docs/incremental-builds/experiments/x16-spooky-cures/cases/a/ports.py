"""usage: ports.py ECO TAG: every Port*Test, as it is and with an unused first `aa : number -> number`: compile, link as a library, run with the port host, compare CHECK lines"""
import sys,os,re,glob,subprocess,shutil
from concurrent.futures import ThreadPoolExecutor
eco,tag=sys.argv[1:3]; only=sys.argv[3:]
R=f'/tmp/fix/a/ports/{tag}'
boot='/tmp/ic/tree/build-native/runtime/src/codegen/eco-boot-native'
def one(a):
    f,bad=a; m=os.path.basename(f)[:-4]; w=f'{R}/{m}-{"aa" if bad else "plain"}'; os.makedirs(w+'/src',exist_ok=True)
    shutil.copy('/work/test/elm/elm.json',w); s=open(f).read(); checks=[c for c in re.findall(r'(?m)^\s*-- CHECK: (.*)$',s) if c.strip()]
    if bad:
        i=[x.end() for x in re.finditer(r'(?m)^import .*\n(?:[ \t]+.*\n)*',s)][-1]; s=s[:i]+'\n\naa : number -> number\naa x =\n    x + 1\n'+s[i:]
    open(f'{w}/src/{m}.elm','w').write(s)
    env=dict(os.environ,ECO_HOME='/tmp/fix/eco-home')
    r=subprocess.run([eco,'make','--optimize','--debug','--output=o.mlir',f'src/{m}.elm'],cwd=w,env=env,stdin=subprocess.DEVNULL,capture_output=True,timeout=200)
    if r.returncode: return m,bad,'COMPILE FAILS '+(r.stdout+r.stderr).decode(errors='replace')[:200],0
    r=subprocess.run([boot,'o.mlir','-o','o.so'],cwd=w,stdin=subprocess.DEVNULL,capture_output=True,timeout=200)
    if r.returncode: return m,bad,'LINK FAILS '+(r.stdout+r.stderr).decode(errors='replace')[-300:],0
    try: r=subprocess.run(['/tmp/rel/bug/host','./o.so'],cwd=w,stdin=subprocess.DEVNULL,capture_output=True,timeout=12)
    except subprocess.TimeoutExpired as e:
        o=((e.stdout or b'')+(e.stderr or b'')).decode(errors='replace'); miss=[c for c in checks if c.strip() not in o]; return m,bad,f'(no worker: host waits for ever) missing {len(miss)} of {len(checks)}',int(not miss)
    o=(r.stdout+r.stderr).decode(errors='replace'); miss=[c for c in checks if c.strip() not in o]
    return m,bad,f'rc={r.returncode} missing {len(miss)} of {len(checks)}',int(r.returncode==0 and not miss)
import itertools
F=[f for f in sorted(set(glob.glob('/work/test/elm/src/*Port*Test.elm')+glob.glob('/work/test/elm/src/Flags*Test.elm')+glob.glob('/work/test/eco-divergence/src/Port*Test.elm'))) if not only or os.path.basename(f)[:-4] in only]
with ThreadPoolExecutor(3) as ex: res=list(ex.map(one,[(f,b) for f in F for b in (False,)]))
for b in (False,):
    q=[x for x in res if x[1]==b]; print(f'{tag} {"with aa" if b else "plain"}: {sum(x[3] for x in q)} of {len(q)} pass'); [print('   ',x[0],x[2]) for x in q if not x[3]]
