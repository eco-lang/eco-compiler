import sys,re,pickle,collections
sys.path[:0]=['/tmp/ic/trace/tools','/tmp/rel/types','/tmp/rel']; from iso import *
F=frags(sys.argv[1]); B=load(F,[k for k in F if code(k)]); pickle.dump(B,open(sys.argv[2],'wb'))
