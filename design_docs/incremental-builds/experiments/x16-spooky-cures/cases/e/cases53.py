import sys; sys.path[:0]=['/tmp/rel']
from h import main
CASES={}
A=main(['X','Y','Hoister'],'''
results : Int -> List String
results n =
    [ String.fromInt (X.x n), String.fromInt (Y.y n), String.fromInt (List.length (Hoister.hoist n)) ]
''')
K='''module K exposing (small)


small : Int -> List Int
small n =
    n :: [ 11, 22, 33 ]
'''
U='''module %s exposing (%s)

import K


%s : Int -> Int
%s n =
    if n <= 0 then
        0

    else
        List.sum (K.small n) + %s (n - 1)
'''
Hh='''module Hoister exposing (hoist)


hoist : Int -> List ( Int, List String )
hoist n =
    if n > 1000 then
        hoist (n - 1)

    else
        [ ( 1, [] ), ( 2, [ "a" ] ) ]
'''
M={'A':A,'K':K,'X':U%(('X',)+('x',)*4),'Y':U%(('Y',)+('y',)*4),'Hoister':Hh}
CASES['inl_const']=dict(what='K.small is copied into X and Y and brings a constant list with it. Y stops using it.',mods=M,edit=[('Y','List.sum (K.small n)','List.sum [ n, 4 ]')])
CASES['inl_const2']=dict(what='the constant in K.small changes; it is copied into X and Y.',mods=M,edit=[('K','[ 11, 22, 33 ]','[ 11, 22, 34 ]')])
CASES['float_zero']=dict(what='0.0 and negate 0.0 in constant lists',mods={'A':main([],'''
results : Int -> List String
results n =
    if n > 1000 then
        results (n - 1)

    else
        List.map (\\x -> String.fromFloat (1 / x)) ([ 0.0, 1.0 ] ++ List.drop (n - n) [ -0.0, 1.0 ])
''')},edit=[('A','n - n','n - 2')])
