import sys,re,pickle,collections
sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; from iso import *
F=frags('/tmp/fix/v/e-r52/self.mlir'); B=load(F,[k for k in F if code(k)]); pickle.dump(B,open('/tmp/fix/e/r52.pkl','wb')); A=pickle.load(open('/tmp/fix/e/base.pkl','rb'))
fw=[k for k in B if k.startswith('Elm_Kernel') and '_$_' in k]; print(len(fw), len([k for k in A if k.startswith('Elm_Kernel') and '_$_' in k]))
print(collections.Counter(B[k].split('sym_name')[0] for k in fw).most_common(12))
print(fw[0]); print(B[fw[0]][:900])
d=[k for k in B if k.startswith('List_foldl') and A.get(k)!=B[k]][:2]
for k in d: print('---',k); print('A',A.get(k,'none')[:1500]); print('B',B[k][:1500])
