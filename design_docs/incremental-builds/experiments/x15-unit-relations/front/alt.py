import hand, re, os, shutil
from hand import *
p=R+'/alt'
if os.path.exists(p): os.rename(p,R+f'/old-alt-{os.getpid()}')
shutil.copytree('/tmp/rel/front/out/cases/comment-base',p,copy_function=shutil.copy2)
s=open(p+'/src/A.elm').read().replace('port module A ','port module B '); open(p+'/src/B.elm','w').write(s)
for i,r in enumerate(['A','A','B','A','B']):
    rc,t=build(p,f'alt{i}',f'src/{r}.elm'); print(r,rc,[l.strip()[:150] for l in t.split('\n') if re.match(r'\s*(STATE|DEFINITIONS)',l)])
print(os.listdir(p+'/eco-stuff'), [os.listdir(x[0])[:20] for x in os.walk(p+'/eco-stuff') if 'mlir-cache' in x[0]][:3])
