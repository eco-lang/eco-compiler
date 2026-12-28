import os, sys, subprocess, shutil, glob, hashlib, re, json
R='/tmp/rel/front/hand'; ECO='/tmp/ic/bin/eco-cur'; env=dict(os.environ, ECO_HOME='/tmp/rel/front/out/eco-home')
def mt(p): return {os.path.basename(f):os.stat(f).st_mtime_ns for f in glob.glob(p+'/eco-stuff/**/*.ecot',recursive=True)}
def md(f): return hashlib.md5(open(f,'rb').read()).hexdigest() if os.path.exists(f) else None
def build(p, tag, root='src/A.elm', flags=('--optimize',)):
    r=subprocess.run([ECO,'make',*flags,'--stats',f'--output={R}/{tag}.mlir',root],cwd=p,env=env,stdin=subprocess.DEVNULL,capture_output=True,timeout=60)
    t=(r.stdout+r.stderr).decode(errors='replace').replace('\r','\n'); open(f'{R}/{tag}.log','w').write(t); return r.returncode,t
def step(name, edit, root='src/A.elm', src='/tmp/rel/front/out/cases/comment-base', flags=('--optimize',)):
    p=f'{R}/{name}'
    if os.path.exists(p): os.rename(p, f'{R}/old-{name}-{os.getpid()}')
    shutil.copytree(src,p,copy_function=shutil.copy2)
    rc0,_=build(p,name+'-0',flags=flags); a=mt(p); edit(p); rc,t=build(p,name+'-1',root,flags); b=mt(p)
    print('=====',name,'exit',rc0,rc,'| compiled:',','.join(k for k in b if a.get(k)!=b[k]) or '-','| output same',md(f'{R}/{name}-0.mlir')==md(f'{R}/{name}-1.mlir'))
    print('\n'.join('   '+l.strip()[:170] for l in t.split('\n') if re.search(r'(?i)reus|definitions|specs? |ERROR|--[A-Z -]*--|AMBIG|DUPLIC|units',l))[:1800])
def sub(p,f,o,n):
    s=open(f'{p}/{f}').read(); assert s.count(o)==1,(f,o,s.count(o)); open(f'{p}/{f}','w').write(s.replace(o,n))
if __name__=='__main__':
    step('noop', lambda p: None)
    step('elmjson_space', lambda p: open(p+'/elm.json','a').write('\n'))
    step('ecot_gone', lambda p: os.rename(glob.glob(p+'/eco-stuff/**/Mid.ecot',recursive=True)[0], R+'/moved-Mid.ecot'))
    def second(p):
        os.makedirs(p+'/lib'); sub(p,'elm.json','[ "src" ]','[ "src", "lib" ]')
    step('srcdir_add', second)
    def shadow(p):
        open(p+'/src/List2.elm','w').write('module List2 exposing (..)\n\n\nx : Int\nx =\n    1\n')
    step('unimported_module', shadow)
    def shadow2(p):
        open(p+'/src/Char.elm','w').write('module Char exposing (..)\n\n\nx : Int\nx =\n    1\n')
    step('module_like_package', shadow2)
    def root2(p):
        s=open(p+'/src/A.elm').read().replace('port module A ','port module B '); open(p+'/src/B.elm','w').write(s)
    step('second_root', root2, root='src/B.elm')
    def dupport(p):
        sub(p,'src/Mid.elm','module Mid exposing (','port module Mid exposing (out, '); sub(p,'src/Mid.elm','pass : Core.Model','port out : String -> Cmd msg\n\n\npass : Core.Model')
    step('dup_port', dupport)
