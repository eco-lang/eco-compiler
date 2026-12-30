import sys; sys.path.insert(0,'/tmp/rel')
from h import main
CASES={}
LOOP='''

spin : Int -> Int -> Int
spin a b =
    if a <= 0 then
        b

    else
        spin (a - 1) (b * 3 + a)
'''
T='''module T exposing (T(..), mk, eval)


type T
    = P Int Int%s


mk : Int -> T
mk n =
    if n > 1000 then
        mk (n - 7)

    else
        P n (n + 1)


eval : T -> Int
eval t =
    case t of
        P a b ->
            a * b
%s'''
PASS='''module %s exposing (%s)

import T exposing (T)


%s : Int -> T -> List T -> List T
%s n t acc =
    if n <= 0 then
        acc

    else
        %s (n - 1) t (t :: acc)
'''
A_pass=main(['Pass','T'],'''
results : Int -> List String
results n =
    List.map (\\t -> String.fromInt (T.eval t)) (Pass.go n (T.mk n) [])
''')
P=PASS%(('Pass',)+('go',)*4)
one=T%('',''); two=T%('\n    | Q String','''
        Q s ->
            String.length s
'''); 
CASES['single2multi']=dict(what='T has one constructor; a second is added. Pass.go only passes T along.',mods={'A':A_pass,'Pass':P,'T':one},edit=[('T','P Int Int','P Int Int\n    | Q String'),('T','            a * b\n','            a * b\n\n        Q s ->\n            String.length s\n')])
CASES['multi_add']=dict(what='T has two constructors; a third is added at the end. Pass.go only passes T along.',mods={'A':A_pass,'Pass':P,'T':two},edit=[('T','    | Q String','    | Q String\n    | R Int Int Int'),('T','            String.length s\n','            String.length s\n\n        R a b c ->\n            a + b + c\n')])
CASES['single_field']=dict(what='the only constructor of T gets a third field. Pass.go only passes T along.',mods={'A':A_pass,'Pass':P,'T':one},edit=[('T','P Int Int','P Int Int Int'),('T','P n (n + 1)','P n (n + 1) 3'),('T','P a b ->','P a b _ ->')])
CASES['ctor_rename']=dict(what='constructor Q is renamed to QQ; Pass.go only passes T along.',mods={'A':A_pass,'Pass':P,'T':two},edit=[('T','    | Q String','    | QQ String'),('T','        Q s ->','        QQ s ->')])
F='''module F exposing (f)


f : Int -> Int -> ( Int, Int )
f a b =
    if a <= 0 then
        ( b, a )

    else
        f (a - 1) (b * 3 + a)
'''
X='''module X exposing (x)

import F


x : Int -> List ( Int, Int )
x n =
    [ F.f n 1, F.f n 2 ]
'''
Z='''module Z exposing (z)

import F


z : Int -> Int
z n =
    if n > 1000 then
        z (n - 3)

    else
        n * 5
'''
Z2=dict(edit=[('Z','        n * 5','        let\n            ( p, q ) =\n                F.f n 9\n        in\n        p * q')])
AXZ=main(['X','Z'],'''
results : Int -> List String
results n =
    String.fromInt (Z.z n) :: List.map (\\( a, b ) -> String.fromInt (a + b)) (X.x n)
''')
CASES['sret_let']=dict(what='X stores the results of F.f; the edit makes Z (unrelated to X) take a result of F.f apart in a let.',mods={'A':AXZ,'F':F,'X':X,'Z':Z},**Z2)
G='''module F exposing (f, g)


f : ( Int, Int ) -> Int -> ( Int, Int )
f pr k =
    let
        ( a, b ) =
            pr
    in
    if k <= 0 then
        ( b, a )

    else
        f ( b + k, a * 3 ) (k - 1)


g : Int -> Int -> ( Int, Int )
g a b =
    if a <= 0 then
        ( b, a )

    else
        g (a - 1) (b * 3 + a)
'''
CASES['psplit_lost']=dict(what='X passes a new tuple to F.f and stores the result; the edit makes Z take a result of F.f apart.',mods={'A':AXZ,'F':G,'X':X.replace('F.f n 1','F.f ( n, 1 ) 4').replace('F.f n 2','F.f ( n, 2 ) 5'),'Z':Z},edit=[('Z','        n * 5','        let\n            ( p, q ) =\n                F.f ( n, 9 ) 3\n        in\n        p * q')])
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
        k + h2 pr (k - 1)


h2 : ( Int, Int ) -> Int -> Int
h2 pr k =
    if k <= 0 then
        7

    else
        h pr (k - 1)
'''
XH='''module X exposing (x)

import F
import H


x : Int -> List ( Int, Int )
x n =
    [ ( H.h (F.g n 1) n, 1 ), ( H.h (F.g n 2) n, 2 ) ]
'''
CASES['psplit_gained']=dict(what='X calls H.h (F.g ..); the edit makes Z take a result of F.g apart in a let, so g gets $sret.',mods={'A':AXZ,'F':G,'H':H,'X':XH,'Z':Z},edit=[('Z','        n * 5','        let\n            ( p, q ) =\n                F.g n 9\n        in\n        p * q')])
CASES['local_rename']=dict(what='a parameter and a local of F.f are renamed.',mods={'A':AXZ,'F':G,'X':X.replace('F.f n 1','F.f ( n, 1 ) 4').replace('F.f n 2','F.f ( n, 2 ) 5'),'Z':Z},edit=[('F','f pr k =\n    let\n        ( a, b ) =\n            pr\n    in\n    if k <= 0 then\n        ( b, a )\n\n    else\n        f ( b + k, a * 3 ) (k - 1)','f pair k =\n    let\n        ( aa, b ) =\n            pair\n    in\n    if k <= 0 then\n        ( b, aa )\n\n    else\n        f ( b + k, aa * 3 ) (k - 1)')])
CASES['field_rename']=dict(what='a field of an open-passed record type is renamed, same order. Pass.go only passes it along.',mods={'A':A_pass.replace('T.eval','T.eval'),'Pass':P,'T':'''module T exposing (T, mk, eval)


type alias T =
    { aa : Int, bb : Int }


mk : Int -> T
mk n =
    if n > 1000 then
        mk (n - 7)

    else
        { aa = n, bb = n + 1 }


eval : T -> Int
eval t =
    t.aa * t.bb
'''},edit=[('T','aa : Int','ab : Int'),('T','aa = n','ab = n'),('T','t.aa','t.ab')])
CASES['alias_wrap']=dict(what='the record type alias of T becomes a wrapper type with one field: callee types change, code of Pass.go same shape.',mods={'A':A_pass,'Pass':P,'T':'''module T exposing (T, mk, eval)


type alias T =
    ( Int, Int )


mk : Int -> T
mk n =
    if n > 1000 then
        mk (n - 7)

    else
        ( n, n + 1 )


eval : T -> Int
eval ( a, b ) =
    a * b
'''},edit=[('T','( Int, Int )','( Int, Int, Int )'),('T','( n, n + 1 )','( n, n + 1, 5 )'),('T','eval ( a, b )','eval ( a, b, _ )')])
