"""sysrun.py VARIANT: the Hash* tests of test/eco-system with cur and VARIANT: CHECK lines, CHECK-MLIR(-NOT) of $hashed, same output"""
import sys,os,re,subprocess,shutil,glob
import resource; resource.setrlimit(resource.RLIMIT_CORE,(0,0))
v=sys.argv[1]; P=['--local-package','eco/kernel=/tmp/ic/tree/eco-kernel','--local-package','eco/system=/tmp/ic/tree/system-kernel','--local-package','eco/experimental=/tmp/ic/tree/experimental-kernel']
S='/work/test/eco-system/src/'
for f in sorted(glob.glob(S+'*Hash*Test.elm')+glob.glob(S+'SeqDict*Test.elm')):
    m=os.path.basename(f)[:-4]; O=[]
    for e in ('cur',v):
        w=f'/tmp/fix/e/sysrun/{m}-{e}'; os.makedirs(w+'/src',exist_ok=True); shutil.copy('/work/test/eco-system/elm.json',w)
        for x in glob.glob(S+'*.elm'):
            if not x.endswith('Test.elm') or x==f: shutil.copy(x,w+'/src')
        r=subprocess.run(['/tmp/ic/bin/eco-cur' if e=='cur' else f'/tmp/fix/v/{e}/eco','make','--optimize','--debug',*P,'--output=o.mlir',f'src/{m}.elm'],cwd=w,env=dict(os.environ,ECO_HOME='/tmp/fix/eco-home'),capture_output=True,stdin=subprocess.DEVNULL)
        if r.returncode: O.append(('COMPILE '+(r.stdout+r.stderr).decode(errors='replace').replace('\r','\n')[-300:],'','')); continue
        r=subprocess.run(['/work/build/runtime/src/codegen/eco-run','--optimize','--no-cache','--jit-threads=2','o.mlir'],cwd=w,capture_output=True,stdin=subprocess.DEVNULL,timeout=100)
        o=re.sub(r'(?s)=== GC.*','',r.stdout.decode(errors='replace'))+re.sub(r'(?s)=== GC.*','',r.stderr.decode(errors='replace'))
        b=open(w+'/o.mlir','rb').read().decode(errors='replace')
        O.append(('\n'.join(l for l in o.split('\n') if not re.match(r'\[(g|caf|eco-run)',l)),sorted(set(re.sub(r'_\$_\d+','',s) for s in re.findall(r'[\w$.]+\$hashed',b))),b))
    t=open(f).read(); bad=[[c for c in re.findall(r'(?m)^\s*-- CHECK: (.*)$',t) if c.strip() not in o[0]] for o in O]
    print(m,'CHECK missing cur/variant',len(bad[0]),len(bad[1]),'same output',O[0][0]==O[1][0],'| $hashed',O[0][1] if O[0][1]==O[1][1] else ('CHANGED',O[0][1],O[1][1]),[l.strip() for l in t.split('\n') if 'CHECK-MLIR-NOT' in l and l.startswith('--')], '' if O[0][0][:7]!='COMPILE' else O[0][0])
