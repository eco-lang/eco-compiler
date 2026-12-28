import subprocess,os,filecmp,shutil
T='/tmp/ic/tree/compiler/src'; D='/tmp/fix/v/all/project/src'; tot=0
for v in ('a-all2','b-fin','c-all','e-all','r77'):
    S=f'/tmp/fix/v/{v}/project/src'; ch=[]
    for r,_,fs in os.walk(S,followlinks=False):
        for f in fs:
            p=os.path.join(r,f); q=os.path.relpath(p,S)
            if f.endswith('.elm') and (not os.path.exists(f'{T}/{q}') or not filecmp.cmp(p,f'{T}/{q}',shallow=False)): ch.append(q)
    print(v,len(ch),'files')
    for q in ch:
        if not os.path.exists(f'{T}/{q}'): shutil.copy(f'{S}/{q}',f'{D}/{q}'); print('  new',q); continue
        r=subprocess.run(['git','merge-file','-p','--diff3','-L','have','-L','base','-L',v,f'{D}/{q}',f'{T}/{q}',f'{S}/{q}'],capture_output=True,cwd='/tmp'); open(f'{D}/{q}','wb').write(r.stdout)
        if r.returncode: print('  CONFLICT',r.returncode,q); tot+=1
print('conflicting files',tot)
