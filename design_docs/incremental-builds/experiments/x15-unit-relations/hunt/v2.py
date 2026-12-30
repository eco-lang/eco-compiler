from var import *
c=cases
def P(C,B=c.HB): return dict(A=c.MA,B=B,C=C)
T='module C exposing (c)\n\n\n%s\n\n\nmk : Int -> T\nmk n =\n    if n > 100 then\n        mk (n - 1)\n\n    else\n        %s\n\n\nc : Int -> String\nc n =\n    case mk n of\n%s'
def ty(d,e,b): return T%(d,e,'\n\n'.join(f'        {p} ->\n            {r}' for p,r in b))
vs=[('base no type',P(c.HC)),('string only',P('module C exposing (c)\n\n\nc : Int -> String\nc n =\n    String.fromInt n\n')),
('enum2',P(ty('type T\n    = X\n    | Y','X',[('X','"x"'),('Y','"y"')]))),('enum3',P(ty('type T\n    = X\n    | Y\n    | Z','X',[('X','"x"'),('Y','"y"'),('Z','"z"')]))),
('one ctor no field',P(ty('type T\n    = X','X',[('X','"x"')]))),('two ctors with fields',P(ty('type T\n    = X Int\n    | Y String','X n',[('X _','"x"'),('Y s','s')]))),
('wrapper Int',P(ty('type T\n    = X Int','X n',[('X k','String.fromInt k')]))),('wrapper String',P(ty('type T\n    = X String','X "s"',[('X k','k')]))),('product',P(ty('type T\n    = X Int Int','X n 1',[('X k _','String.fromInt k')]))),
('record',P(ty('type alias T =\n    { a : Int, b : Int }','{ a = n, b = 2 }',[('r','String.fromInt r.a')]))),
('maybe-shaped String',P(ty('type T\n    = X String\n    | Y','X "s"',[('X s','s'),('Y','"y"')])))]
if __name__=='__main__': show(vs,'B_')
