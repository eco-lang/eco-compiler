"""self.py NAME: compile the compiler's own (unedited) source from scratch with v/NAME/eco and compare with the unchanged compiler's output, function by
function: equal text; equal up to names; other. Leaves v/NAME/self.mlir."""
import sys,os,subprocess,shutil,re,collections,time
sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; from iso import *
n=sys.argv[1]; V=f'/tmp/fix/v/{n}'; T='/tmp/ic/tree'; w=V+'/selfp'; os.makedirs(w,exist_ok=True)
if not os.path.exists(w+'/src'):
    for x in ('elm.json','src','src-kernel','version'):
        s='/tmp/ic/base/project/'+x; (os.symlink(os.path.realpath(s),w+'/'+x) if os.path.isdir(s) else shutil.copy(s,w))
if os.path.exists(w+'/eco-stuff'): os.rename(w+'/eco-stuff',f'{w}/old-{int(time.time())}')
env=dict(os.environ,ECO_HOME='/tmp/fix/eco-home'); t=time.time()
r=subprocess.run(['flock','/tmp/fix/heavy.lock',V+'/eco','make','--optimize','--kernel-package','eco/compiler','--local-package',f'eco/kernel={T}/eco-kernel','--local-package',f'eco/system={T}/system-kernel','--config',T+'/compiler/cmake/bootstrap/caches-off.json',f'--output={V}/self.mlir','src/Terminal/Main.elm'],cwd=w,env=env,stdin=subprocess.DEVNULL,capture_output=True)
if r.returncode: print('FAILED',re.sub(r'(?s)=== GC.*','',(r.stdout+r.stderr).decode(errors='replace').replace('\r','\n'))[-1500:]); sys.exit(1)
print('compiled in %.0f s (loaded machine: not a measurement)'%(time.time()-t))
A,B=[(lambda F:load(F,[k for k in F if code(k)]))(frags(p)) for p in ('/tmp/ic/base/cold.mlir',V+'/self.mlir')]
mask=lambda s:re.sub(r'_\$_\d+(_\d+)?','_$_H',s); size=lambda X:sum(map(len,X.values()))
same=sum(1 for k,v in A.items() if B.get(k)==v); ca,cb=(collections.Counter(mask(v) for v in X.values()) for X in (A,B)); eq=sum((ca&cb).values())
print(f'functions {len(A)} -> {len(B)}; text {size(A)/1e6:.2f} -> {size(B)/1e6:.2f} MB; identical {same}; equal up to hashes in names {eq}; other {len(B)-eq}')
oth=collections.Counter(re.sub(r'_\$_\d+(_\d+)?.*','',k) for k,v in B.items() if mask(v) not in ca); print('  others by function:',oth.most_common(12))
