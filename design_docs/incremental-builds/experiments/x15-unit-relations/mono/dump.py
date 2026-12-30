# dump.py CASE TAG(base|warm|clean): builds the case's project from nothing with names.dump and lss.report
import sys,json,os,subprocess,shutil
c,t=sys.argv[1:3]; R='/tmp/rel/mono/out'
src=f'{R}/cases/{c}-{t}/src'; d=f'{R}/dump/{c}-{t}-{os.getpid()}'; os.makedirs(d)
shutil.copytree(src,d+'/src'); shutil.copy(f'{R}/cases/{c}-{t}/elm.json',d)
cfg={'names':{'dump':d+'/names.txt'},'mono':{'lss':{'report':True}}}
json.dump(cfg,open(d+'/cfg.json','w'))
r=subprocess.run(['/tmp/ic/bin/eco-cur','make','--optimize','--stats','--config',d+'/cfg.json',f'--output={d}/o.mlir','src/A.elm'],cwd=d,env=dict(os.environ,ECO_HOME=R+'/eco-home'),stdin=subprocess.DEVNULL,capture_output=True,timeout=100)
open(d+'/log','wb').write(r.stdout+r.stderr); print(r.returncode,d)
