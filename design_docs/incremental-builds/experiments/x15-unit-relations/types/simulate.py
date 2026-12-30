import pickle,collections,sys,re; sys.path[:0]=['/tmp/rel/types','/tmp/rel']
from iso import *
hit=pickle.load(open('hit.pkl','rb')); D='/tmp/ic/scale/dumps'
def syms(t): return {l.split('\t')[2] for l in open(f'{D}/{t}/slices') if l.startswith('spec\t')}
B,E=syms('base'),syms('x12-e4'); hit=[h for h in hit if h[3] in B]; print('live specs joined',len(hit),'of',len(B))
F=frags(f'{D}/base/out.mlir'); PB=prep(load(F,[k for k in F if code(k)])); L,_=refine(PB,set(),None,60)
bykey=collections.defaultdict(list)
for h in hit: bykey[(h[0],h[1])].append(h)
print('distinct (function, shape name)',len(bykey))
cl=lambda g:{L.get(h[3],'?'+h[3]) for h in g}
multi=[g for g in bykey.values() if len(g)>1]; bad=[g for g in multi if len(cl(g))>1]
print('names shared by several specs',len(multi),'holding',sum(map(len,multi)),'specs; of these names, all specs have equal code:',len(multi)-len(bad),'; code differs:',len(bad),'names,',sum(map(len,bad)),'specs')
print('  where code differs:',collections.Counter(g[0][0] for g in bad).most_common(10))
ren=[h for h in hit if h[3] not in E]; sr=[h for h in ren if len(cl(bykey[(h[0],h[1])]))==1]
print('renamed by x12-e4 among them',len(ren),'; shape name mentions no record so it would stay:',len(ren),'; and is unambiguous for',len(sr))
gen=collections.defaultdict(set)
for h in hit: gen[h[0]].add(re.sub(r'-\{.*?\}->','->',h[2]))
one=[h for h in ren if len(gen[h[0]])==1]; print('renamed specs whose function has only one type apart from lambda sets (not generic, or used at one type):',len(one)); print('renamed by function:',collections.Counter(h[0] for h in ren).most_common(12))
