import sys; sys.path.insert(0,'/tmp/rel')
from h import main
CASES={}
Z='''module Z exposing (z)

import F


z : Int -> Int
z n =
    if n > 1000 then
        z (n - 3)

    else
        n * 5
'''
AXZ=main(['X','Z'],'''
results : Int -> List String
results n =
    String.fromInt (Z.z n) :: List.map (\\( a, b ) -> String.fromInt (a + b)) (X.x n)
''')
F='''module F exposing (f, g)


f : ( Int, Int ) -> Int -> ( Int, Int )
f pr k =
    let
        ( a, b ) =
            pr
    in
    if k <= 0 then
        ( b, a )

    else
        f2 [ ( b, a * 3 ), ( k, k ) ] (k - 1)


f2 : List ( Int, Int ) -> Int -> ( Int, Int )
f2 xs k =
    case xs of
        [] ->
            ( k, k )

        p :: _ ->
            f p (k - 1)


g : Int -> Int -> ( Int, Int )
g a b =
    if a <= 0 then
        ( b, a )

    else
        g (a - 1) (b * 3 + a)
'''
H='''module H exposing (h)


h : ( Int, Int ) -> Int -> Int
h pr k =
    let
        ( a, b ) =
            pr
    in
    if k <= 0 then
        a * b

    else
        k + h2 [ ( b, a ), ( a, k ) ] (k - 1)


h2 : List ( Int, Int ) -> Int -> Int
h2 xs k =
    case xs of
        [] ->
            k

        p :: rest ->
            h p (k - 1) + h2 rest k
'''
def zed(e): return [('Z','        n * 5','        let\n            ( p, q ) =\n                '+e+'\n        in\n        p * q')]
CASES['psplit_lost']=dict(what='(i) X passes new tuples to F.f and stores the results; Z starts to take a result of F.f apart in a let.',mods={'A':AXZ,'F':F,'Z':Z,'X':'module X exposing (x)\n\nimport F\n\n\nx : Int -> List ( Int, Int )\nx n =\n    [ F.f ( n, 1 ) 4, F.f ( n, 2 ) 5 ]\n'},edit=zed('F.f ( n, 9 ) 3'))
CASES['psplit_gained']=dict(what='(ii) X calls H.h (F.g ..); Z starts to take a result of F.g apart in a let.',mods={'A':AXZ,'F':F,'H':H,'Z':Z,'X':'module X exposing (x)\n\nimport F\nimport H\n\n\nx : Int -> List ( Int, Int )\nx n =\n    [ ( H.h (F.g n 1) n, 1 ), ( H.h (F.g n 2) n, 2 ) ]\n'},edit=zed('F.g n 9'))
L='''module L exposing (step, use)


step : Int -> List Int -> Int -> Int
step k ys =
    let
        w =
            List.length ys * k
    in
    \\x -> x * w + k


use : Int -> Int
use n =
    n + 1
'''
CASES['lambda_ordinal']=dict(what='L.step gets another closure in front of the one it returns; X only maps L.step over a list.',mods={'A':main(['X'],'''
results : Int -> List String
results n =
    List.map String.fromInt (X.x n)
'''),'L':L,'X':'module X exposing (x)\n\nimport L\n\n\nx : Int -> List Int\nx n =\n    List.map (L.step n [ n, 2 ]) (List.range 1 n)\n'},edit=[('L','            List.length ys * k','            List.length (List.filter (\\y -> y > k) ys) * k')])
PK='''module P exposing (pick)


pick : Int -> Int -> Int
pick k =
    if k == 1 then
        g1

    else if k == 2 then
        g2

    else
        g1


g1 : Int -> Int
g1 a =
    if a > 1000 then
        g1 (a - 7)

    else
        a + 1


g2 : Int -> Int
g2 a =
    if a > 1000 then
        g2 (a - 9)

    else
        a + 2


g3 : Int -> Int
g3 a =
    if a > 1000 then
        g3 (a - 11)

    else
        a + 3
'''
CASES['member_added']=dict(what='P.pick returns g1 or g2; the edit makes it g1, g2 or g3. X stores what pick returns; Y passes X\'s list along.',mods={'A':main(['X','Y'],'''
results : Int -> List String
results n =
    List.map (\\h -> String.fromInt (h n)) (Y.y n (X.x n) [])
'''),'P':PK,'X':'module X exposing (x)\n\nimport P\n\n\nx : Int -> List (Int -> Int)\nx n =\n    if n > 1000 then\n        x (n - 3)\n\n    else\n        [ P.pick n, P.pick (n + 1) ]\n','Y':'module Y exposing (y)\n\n\ny : Int -> List (Int -> Int) -> List (Int -> Int) -> List (Int -> Int)\ny n fs acc =\n    if n <= 0 then\n        acc\n\n    else\n        y (n - 1) fs (fs ++ acc)\n'},edit=[('P','    else\n        g1\n\n\ng1','    else\n        g3\n\n\ng1')])
CASES['const_thunk']=dict(what='K.size changes from 17 to 18; J.size = K.size; X uses J.size in a list.',mods={'A':main(['X'],'''
results : Int -> List String
results n =
    List.map String.fromInt (X.x n)
'''),'K':'module K exposing (size)\n\n\nsize : Int\nsize =\n    17\n','J':'module J exposing (size)\n\nimport K\n\n\nsize : Int\nsize =\n    K.size * 3 + 1\n','X':'module X exposing (x)\n\nimport J\n\n\nx : Int -> List Int\nx n =\n    if n > 1000 then\n        x (n - 3)\n\n    else\n        [ J.size, n + J.size ]\n'},edit=[('K','    17','    18')])
CASES['const_thunk_limit']=dict(what='J.size grows from 23 to 27 nodes with the same value; X uses it.',mods={'A':CASES['const_thunk']['mods']['A'],'X':CASES['const_thunk']['mods']['X'],'J':'module J exposing (size)\n\n\nsize : Int\nsize =\n    '+' + '.join(['modBy 7 3']*6)+'\n'},edit=[('J','modBy 7 3 + modBy 7 3 + modBy 7 3 + modBy 7 3 + modBy 7 3 + modBy 7 3',' + '.join(['modBy 7 3']*6+['modBy 7 7','modBy 7 7','modBy 7 7']))])
big='module Big exposing (..)\n'+''.join('\n\nf%d : Int -> Int\nf%d a =\n    if a > %d then\n        f%d (a - %d)\n\n    else\n        a * %d\n'%(i,i,1000+i,i,i+3,i+2) for i in range(260))
CASES['bucket']=dict(what='256 specs of Big are live; C starts to call one more function of Big, which is not edited.',mods={'A':main(['Big','C'],'\nresults : Int -> List String\nresults n =\n    List.map String.fromInt (C.c n :: ['+', '.join('Big.f%d n'%i for i in range(256))+'])\n'),'Big':big,'C':'module C exposing (c)\n\nimport Big\n\n\nc : Int -> Int\nc n =\n    if n > 1000 then\n        c (n - 1)\n\n    else\n        n\n'},edit=[('C','        n\n','        Big.f256 n\n')])
hz=lambda nm,l:'module %s exposing (%s)\n\n\n%s : Int -> List Int\n%s n =\n    if n > 1000 then\n        %s (n - 1)\n\n    else\n        %s ++ [ n ]\n'%(nm.upper(),nm,nm,nm,nm,l)
CASES['hoist_share']=dict(what='Y gets another constant list; X has constant lists of its own.',mods={'A':main(['X','Y'],'\nresults : Int -> List String\nresults n =\n    List.map String.fromInt (X.x n ++ Y.y n)\n'),'X':hz('x','(if n > 3 then [ 1, 2, 3 ] else if n > 2 then [ 4, 5, 6 ] else if n > 1 then [ 7, 8, 9 ] else if n > 0 then [ 11, 5, 6 ] else [ 10, 11 ])'),'Y':hz('y','[ 21, 22 ]')},edit=[('Y','[ 21, 22 ]','[ 21, 22, 23 ]')])
CASES['typedesc']=dict(what='Z starts to print a value of T; X only builds T values and Y only passes them.',mods={'A':main(['X','Z'],'\nresults : Int -> List String\nresults n =\n    Z.z (X.x n) :: List.map X.show (X.x n)\n'),'X':'module X exposing (T(..), x, show)\n\n\ntype T\n    = P Int\n    | Q Int Int\n\n\nx : Int -> List T\nx n =\n    if n > 1000 then\n        x (n - 1)\n\n    else\n        [ P n, Q n 2 ]\n\n\nshow : T -> String\nshow t =\n    case t of\n        P a ->\n            String.fromInt a\n\n        Q a b ->\n            String.fromInt (a + b)\n','Z':'module Z exposing (z)\n\nimport X\n\n\nz : List X.T -> String\nz ts =\n    if List.length ts > 1000 then\n        z (List.drop 1 ts)\n\n    else\n        "none"\n'},flags=['--optimize','--debug'],edit=[('Z','        "none"','        Debug.toString ts')])
CASES['order_swap']=dict(what='the two constructors of T change places. Y only passes T along; X matches.',mods={'A':main(['X','Y'],'\nresults : Int -> List String\nresults n =\n    List.map X.show (Y.y n (X.x n) [])\n'),'X':CASES['typedesc']['mods']['X'],'Y':'module Y exposing (y)\n\nimport X\n\n\ny : Int -> List X.T -> List X.T -> List X.T\ny n fs acc =\n    if n <= 0 then\n        acc\n\n    else\n        y (n - 1) fs (fs ++ acc)\n'},edit=[('X','    = P Int\n    | Q Int Int','    = Q Int Int\n    | P Int')])
