from var import *; from v2 import P; import cases as c
S='module C exposing (c)\n\n\nc : Int -> String\nc n =\n    %s\n'
A2=c.MA.replace('[ B.b n, C.c n ]','[ B.b n ]').replace('import C\n','')
vs=[('const',P(S%'"h"')),('fromInt',P(S%'String.fromInt n')),('A without C',dict(A=A2,B=c.HB)),('A twice b',dict(A=c.MA.replace('C.c n','B.b (n + 1)').replace('import C\n',''),B=c.HB)),('append',P(S%'"h" ++ String.fromInt n')),
('if',P(S%'if n > 3 then\n        "a"\n\n    else\n        "b"')),('list',P(S%'String.concat [ "a", "b" ]'))]
if __name__=='__main__': show(vs,'B_')
