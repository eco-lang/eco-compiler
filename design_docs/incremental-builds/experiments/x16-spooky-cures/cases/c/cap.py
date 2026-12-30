"""usage: cap.py CASES.py OUTDIR [case..]: run h.py cases with mono.lss.maxSetSize = 1 merged into the config"""
import sys,os,json,importlib.util
sys.path.insert(0,'/tmp/fix'); sys.path.insert(0,'/tmp/rel')
src,out=sys.argv[1:3]
w=f'/tmp/fix/c/capcase_{os.getpid()}.py'
open(w,'w').write(f'''import importlib.util
s=importlib.util.spec_from_file_location("orig",{src!r}); m=importlib.util.module_from_spec(s); s.loader.exec_module(m); CASES=m.CASES
for c in CASES.values(): c["config"]=dict(c.get("config",{{}}),mono={{"lss":{{"maxSetSize":1}}}})
''')
import h; h.run(w,out,sys.argv[3:])
