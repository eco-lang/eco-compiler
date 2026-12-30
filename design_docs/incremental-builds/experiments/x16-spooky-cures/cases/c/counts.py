"""counts.py FILE..: how calls are made, in the whole output"""
import sys,re,collections
sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; from iso import *
K=['eco.papExtend','_call_kind = "singleton_fast"','_call_kind = "segmentation_unknown"','_call_kind = "generic_apply"','_call_kind = "direct_known_segmentation"','_stage_hint','eco.papCreate','eco.allocate_closure','"eco.call"','_fast_evaluator','_callback_','func.func']
for p in sys.argv[1:]:
    F=frags(p); A=load(F,[k for k in F if code(k)]); t='\n'.join(A.values())
    print(p,len(A)); [print('   ',k,t.count(k)) for k in K]
    print('   kinds',collections.Counter(re.findall(r'_call_kind = "(\w+)"',t)))
