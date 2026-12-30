"""every spooky case, unchanged compiler and 'all': which units outside the edited modules, their importers and new/pool units change bytes"""
import subprocess,re,os,sys
from concurrent.futures import ThreadPoolExecutor
R='/tmp/rel/'; L=[('h',R+'opt/cases.py',c,r) for c,r in (('maybe-untags','R27'),('rec-unerases-int','R28'),('rec-unerases-str','R28'),('port-unnulls','R29'),('cycle-elect','R31'),('first-erased','R54'),('papres','R37'),('hof2','R38'),('rep6i','R42'),('rs-forwarder','R52'),('rs-hoist','R53'))]
L+=[('h',R+'mono/cases.py',c,r) for c,r in (('sigord','R19'),('merge1','R40'),('merge2','R40'),('varctor6','R41'),('rename','R35'))]+[('h',R+'hunt/cases.py',c,r) for c,r in (('list1r','R76'),('listswap','R76'),('meet3','R29'))]+[('h1',R+'hunt/cases.py',c,'R77') for c in ('knownbytes','hollow')]
L+=[('h',R+'codegen/cases3.py','psplit_lost2','R45'),('h',R+'codegen/cases2.py','psplit_gained','R45'),('h','/tmp/fix/e/cases46.py','hashed_lost','R46'),('h','/tmp/fix/b/cases.py','pap4','R37')]
def one(a):
    (h,f,c,r),v=a; e=dict(os.environ,ECO='/tmp/ic/bin/eco-cur' if v=='cur' else f'/tmp/fix/v/{v}/eco')
    t=subprocess.run(['timeout','100','python3',f'/tmp/fix/{h}.py',f,f'/tmp/fix/me/ca/{v}-{c}',c],env=e,capture_output=True,text=True,cwd='/tmp/fix').stdout
    w='True' if 'warm == clean True' in t else 'NO' if 'warm == clean' in t else 'NORUN'
    un=[(m[0],m[1],'same' if 'IDENT' in m[2] else 'new' if 'NEW' in m[2] else 'CHANGED') for m in re.findall(r'UNIT generated: (\S+)\s+\[(.*?)\]\s+(.*)',t)]
    return w,[f"{u.split('/')[-1].replace('project:','')}:{s}" for u,d,s in un if d!='edited itself' and s!='new' and not u.startswith('typedesc')]
J=[(x,v) for x in L for v in ('cur',sys.argv[1])]
with ThreadPoolExecutor(int(sys.argv[2])) as ex: O=list(ex.map(one,J))
for i,x in enumerate(L): print(f"{x[3]:4} {x[2]:17} warm==clean {O[2*i][0]}/{O[2*i+1][0]}  before: {' '.join(O[2*i][1]) or '-'}   after: {' '.join(O[2*i+1][1]) or '-'}")
