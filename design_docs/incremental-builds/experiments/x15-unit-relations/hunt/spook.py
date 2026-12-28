"""units of modules in another cluster than the edited one: generated or changed"""
import sys,json,collections as C; sys.path.insert(0,'/tmp/rel/hunt'); import gen,hunt
def cl(m): return gen.cluster(m)[0]
tot=C.Counter()
def analyse(f,pr=True):
    for l in open(f'/tmp/rel/hunt/runs/{f}.jsonl'):
        r=json.loads(l)
        if 'U' not in r: continue
        ed={cl(m) for m in r['edited'] if m!='Main'}
        if r['op']=='add_suite': ed|={cl(r['desc'].split()[1])}
        new=set(r['edited'])
        x=[(u,s) for u,d,s in r['U'] if hunt.umod(u) not in (None,'pkg','Main') and cl(hunt.umod(u)) not in ed and hunt.umod(u) not in new]
        F=[u for u,d in r['F'] if hunt.umod(u) not in (None,'pkg','Main') and cl(hunt.umod(u)) not in ed and hunt.umod(u) not in new]
        yield r,x,F
if __name__=='__main__':
    for f in sys.argv[1].split(','):
        for r,x,F in analyse(f):
            tot['edits']+=1; tot['spooky generated']+=bool(x); tot['spooky changed']+=bool(F)
            if (x or F) and not (r['op'] in('swap_suites','drop_suite') ):
                sl=[(s[0].rsplit('_$_',1)[0],s[3]) for s in r['slices'] if hunt.umod(s[1]) in {hunt.umod(u) for u,_ in x}]
                print(f,r['i'],r['op'],'|',r['desc'][:150].replace('\n',' '),'\n     ',' '.join(f"{u.split(':')[1]}={s}" for u,s in x)[:200],'|',sl[:3])
    print(dict(tot))
