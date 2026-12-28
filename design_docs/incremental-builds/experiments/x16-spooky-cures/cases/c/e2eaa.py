"""usage: e2eaa.py NAME K [jobs]: every K-th test program with an unused `aa : number -> number` put in it; output compared with that of the unchanged program by the unchanged compiler"""
import sys,json,re,os
name,K,jobs=sys.argv[1],int(sys.argv[2]),int(sys.argv[3]); sys.argv=['e2e.py','cur','--every',str(K),'--jobs',str(jobs)]
exec(open('/tmp/fix/e2e.py').read())
import shutil as _s
D=f'/tmp/fix/c/aasrc'; n=0; bad=[]; comp=[]
def aa(d,f):
    m=os.path.basename(f)[:-4]; s=open(f).read(); imps=[x.end() for x in re.finditer(r'(?m)^import .*\n(?:[ \t]+.*\n)*',s)]
    if not imps or re.search(r'(?m)^aa\b',s): return None
    s=s[:imps[-1]]+'\n\naa : number -> number\naa x =\n    x + 1\n'+s[imps[-1]:]; os.makedirs(f'{D}/{name}/{d}',exist_ok=True); p=f'{D}/{name}/{d}/{m}.elm'; open(p,'w').write(s); return p
G=[(d,f,aa(d,f)) for d,f in F]; G=[x for x in G if x[2]]
_eco=eco; eco=lambda n:_eco(name)
def go(x):
    d,f,p=x; return f,one(name+'-aa',d,p)
with ThreadPoolExecutor(jobs) as ex: R=dict(ex.map(go,G))
dif=[f for f in R if R[f]['o']!=B[f]['o']]; c=[f for f in dif if R[f]['o'].startswith('COMPILE')]
print(f'{name} with aa: {len(R)} programs; output differs from the plain program: {len(dif)} (of which compile failures {len(c)})')
for f in dif[:12]: print('  ',os.path.basename(f),repr(R[f]['o'][-120:]))
