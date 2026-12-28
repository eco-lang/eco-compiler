import glob,collections,sys
pre=collections.Counter();ex=collections.defaultdict(set);roots=collections.Counter()
for f in glob.glob(f'/tmp/fix/a/census/{sys.argv[1]}/*/rep.txt'):
    m=f.split('/')[-2]; er={}
    for l in open(f):
        c=l.rstrip('\n').split('\t')
        if c[0]=='DUMP.ROOT': roots[c[1][:160]]+=1
        if c[0]=='DUMP.POST' and c[4]!='-' and 0: pass
        if c[0]=='DUMP.PRE' and c[3]=='1' and c[5]=='0': 
            sh=c[7].split('|')
            k='wrapper' if len(sh)==1 and sh[0].count(';')==0 and '()' not in sh[0] else 'maybe-like' if len(sh)==2 and '()' in c[7] else None
            if k: ex[(k,c[2][:110],'inst' if c[3]=='1' else '')].add(m)
for k,v in sorted(ex.items(),key=lambda x:-len(x[1]))[:60]: print(len(v),k,sorted(v)[:2])
print(); [print(n,r) for r,n in roots.most_common(60)]
