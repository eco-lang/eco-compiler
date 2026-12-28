"""runc.py VARIANT CASEFILE CASE...: compile base+edited state of each case with unchanged and variant compiler and compare what the programs print"""
import sys,os,re,subprocess,shutil,importlib.util,hashlib
import resource; resource.setrlimit(resource.RLIMIT_CORE,(0,0))
sys.path[:0]=['/tmp/rel','/tmp/fix']
v,cf,*names=sys.argv[1:]; s=importlib.util.spec_from_file_location('c',cf); m=importlib.util.module_from_spec(s); s.loader.exec_module(m)
def fix(a):
    return re.sub(r'(?s)main : Program.*',r'''main : Program () Int ()
main =
    Platform.worker
        { init = \\_ -> ( List.foldl (\\n k -> let _ = Debug.log "out" (String.join "," (results n)) in k + n) 0 [ %s ], Cmd.none )
        , update = \\_ mm -> ( mm, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }
'''.replace('%s',os.environ.get('NS','0, 1, 2, 3, 5, 1001')).replace('\\\\','\\\\'),a).replace('port module','module').replace('port out : String -> Cmd msg','')
for n in names or m.CASES:
    c=m.CASES[n]; mods=dict(c['mods']); outs=[]
    for state in ('base','edit'):
        if state=='edit':
            for f,a,b in c['edit']: assert a in mods[f]; mods[f]=mods[f].replace(a,b)
        for e in ('cur',v):
            w=f'/tmp/fix/e/runc/{n}-{state}-{e}'; os.makedirs(w+'/src',exist_ok=True)
            shutil.copy('/tmp/fix/e/sys/elm.json' if '--local-package' in c.get('flags',[]) else '/tmp/ic/trace/base/elm.json',w+'/elm.json')
            for k,t in mods.items(): open(f'{w}/src/{k}.elm','w').write(fix(t) if k=='A' else t)
            r=subprocess.run(['/tmp/ic/bin/eco-cur' if e=='cur' else f'/tmp/fix/v/{e}/eco','make','--debug',*c.get('flags',['--optimize']),'--output=o.mlir','src/A.elm'],cwd=w,env=dict(os.environ,ECO_HOME='/tmp/fix/eco-home'),capture_output=True,stdin=subprocess.DEVNULL)
            if r.returncode: print(n,state,e,'COMPILE',(r.stdout+r.stderr).decode(errors='replace').replace('\r','\n')[-500:]); continue
            r=subprocess.run(['/work/build/runtime/src/codegen/eco-run','--optimize','--no-cache','--jit-threads=2','o.mlir'],cwd=w,capture_output=True,stdin=subprocess.DEVNULL,timeout=30)
            o=re.findall(r'(?m)^out: .*',(r.stdout+r.stderr).decode(errors='replace')); outs.append(o)
            if e!='cur': print(n,state,'same output:',outs[-1]==outs[-2],len(o),'lines',o[2:4] if n=='float_zero' or not o else '')
