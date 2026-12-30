import glob,re,collections,sys
K=collections.Counter(); P=collections.Counter(); ex=collections.defaultdict(list)
for f in glob.glob(f'/tmp/fix/a/census/{sys.argv[1]}/*/rep.txt'):
    t=open(f).read(); m=f.split('/')[-2]
    def g(n,rx):
        x=re.search(rx,t); v=int(x.group(1)) if x else 0; K[n]+=v; P[n]+=v>0
        if v: ex[n].append(m)
    g('erased inst',r'\((\d+) instantiations'); g('erase: kernel-visible',r'excluded kernel-visible (\d+), viewed'); g('erase: var',r'viewed through a type variable (\d+)'); g('erase: cyclic',r'cyclic (\d+)'); g('erase: unboxed',r'unboxed (\d+)')
    g('nullable',r'nullable-maybe: (\d+)'); g('null: kernel-visible',r'nullable-maybe.*excluded kernel-visible (\d+)'); g('null: meets',r'meeting another view (\d+)'); g('null: recursive',r'recursive (\d+)'); g('null: spare',r'spare null words (\d+)')
    g('tagged',r'tagged-unions: (\d+)'); g('tag: nullable-payload',r'nullable-payload (\d+)'); g('tag: meets',r', meets (\d+)'); g('tag: kernel-visible',r'tagged-unions.*kernel-visible (\d+)')
for n in K: print(f'{n:26} types {K[n]:6} programs {P[n]:4}  {ex[n][:4]}')
