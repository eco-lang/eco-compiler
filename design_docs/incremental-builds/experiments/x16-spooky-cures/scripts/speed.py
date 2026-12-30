"""alternate clean self-compiles of the unedited compiler source by compilers built from the same source; one at a time; load checked before each run"""
import subprocess,os,re,time,sys,json,hashlib
T='/tmp/ic/tree'; W='/tmp/fix/me/sp'; w=W+'/p'; os.makedirs(w,exist_ok=True)
if not os.path.exists(w+'/src'):
    subprocess.run(['cp','/tmp/ic/base/project/elm.json',w]); subprocess.run(['cp','-r','/tmp/ic/base/project/version',w]); [os.symlink(os.path.realpath('/tmp/ic/base/project/'+x),w+'/'+x) for x in ('src','src-kernel')]
env=dict(os.environ,ECO_HOME='/tmp/fix/eco-home'); names=sys.argv[1].split(','); rounds=int(sys.argv[2])
def busy():
    r=lambda:list(map(int,open('/proc/stat').readline().split()[1:9])); a=r(); time.sleep(3); b=r(); d=[y-x for x,y in zip(a,b)]; return 12*(1-(d[3]+d[4])/sum(d))
for k in range(rounds):
    for n in (names if k%2==0 else names[::-1]):
        b=busy()
        for _ in range(40):
            if b<0.7: break
            time.sleep(5); b=busy()
        if os.path.exists(w+'/eco-stuff'): os.rename(w+'/eco-stuff',W+f'/old-{time.time():.0f}')
        c0=os.times(); t=time.time(); r=subprocess.run([f'{W}/{n}','make','--optimize','--kernel-package','eco/compiler','--local-package',f'eco/kernel={T}/eco-kernel','--local-package',f'eco/system={T}/system-kernel','--config',T+'/compiler/cmake/bootstrap/caches-off.json',f'--output={W}/{n}.mlir','src/Terminal/Main.elm'],cwd=w,env=env,stdin=subprocess.DEVNULL,capture_output=True); el=time.time()-t
        c1=os.times(); o=(r.stdout+r.stderr).decode(errors='replace'); m=re.search(r'Objects allocated:\s+(\d+)',o)
        print(json.dumps(dict(n=n,k=k,busy=round(b,2),rc=r.returncode,s=round(el,2),cpu=round(c1[2]+c1[3]-c0[2]-c0[3],1),obj=m and m.group(1),md5=hashlib.md5(open(f'{W}/{n}.mlir','rb').read()).hexdigest()[:8])),flush=True)
