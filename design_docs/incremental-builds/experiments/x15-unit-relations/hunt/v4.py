from var import *; from v2 import P; import cases as c
H_=c.HC
D='module C exposing (c)\n\n\n%s\n\n\nc : Int -> String\nc n =\n    %s\n'
vs=[('base',P(H_)),('Box String',P(H_.replace(': Box a',': Box String'))),('Box Int',P(H_.replace(': Box a',': Box Int'))),
('known enum',P(D%('type T\n    = X\n    | Y','case X of\n        X ->\n            "x"\n\n        Y ->\n            "y"'))),
('known maybe',P(D%('z : Int\nz =\n    1','case Just n of\n        Just k ->\n            String.fromInt k\n\n        Nothing ->\n            "y"'))),
('known pair',P(D%('z : Int\nz =\n    1','case ( n, 1 ) of\n        ( k, _ ) ->\n            String.fromInt k'))),
('known ctor field',P(D%('type T\n    = X Int\n    | Y','case X n of\n        X k ->\n            String.fromInt k\n\n        Y ->\n            "y"'))),
('ctor order',P(H_.replace('    = Box a\n    | Hollow','    = Hollow\n    | Box a')))]
if __name__=='__main__': show(vs,'B_')
