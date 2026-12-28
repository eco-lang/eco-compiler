import sys; sys.path[:0]=['/tmp/rel']
from h import main
CASES={}
FL=['--optimize','--local-package','eco/kernel=/tmp/ic/tree/eco-kernel','--local-package','eco/system=/tmp/ic/tree/system-kernel','--local-package','eco/experimental=/tmp/ic/tree/experimental-kernel']
G='''module G exposing (P(..), g)


type P
    = P Int (List Int)


g : ( Int, Int ) -> Int -> P
g pr n =
    let
        ( a, b ) =
            pr
    in
    if n <= 0 then
        P a [ b, a ]

    else if n > 1000 then
        g ( b, a ) (n - 2)

    else
        P (a * 3) [ a, n ]
'''
X='''module X exposing (x)

import G
import Hash


x : Int -> ( Int, Int ) -> List (Hash.Hashed G.P)
x n pr =
    if n > 1000 then
        x (n - 1) pr

    else
        [ Hash.hashed (G.g pr n), Hash.hashed (G.g pr (n + 1)) ]
'''
X0=X.replace('[ Hash.hashed (G.g pr n), Hash.hashed (G.g pr (n + 1)) ]','[ Hash.hashed (G.P n []) ]')
Z='''module Z exposing (z)

import G


z : Int -> Int
z n =
    if n > 1000 then
        z (n - 3)

    else
        n * 5
'''
A=main(['X','Z','G','Hash'],'''
results : Int -> List String
results n =
    String.fromInt (Z.z n)
        :: List.map (\\h -> case Hash.value h of
            G.P a bs -> String.fromInt (a + List.sum bs)) (X.x n (pair n))


pair : Int -> ( Int, Int )
pair n =
    if n > 1000 then
        pair (n - 1)

    else
        ( n, n + 1 )
''')
z1='''        let
            p =
                G.g ( n, 2 ) 3
        in
        case p of
            G.P a bs ->
                a * 2 + List.length bs'''
CASES['hashed_lost']=dict(what='X hashes the result of G.g; Z starts to take a result of G.g apart. X is not edited.',flags=FL,mods={'A':A,'G':G,'X':X,'Z':Z},edit=[('Z','        n * 5',z1)])
CASES['hashed_lost2']=dict(what='X hashes the result of G.g; Z starts to pass G.g a fresh tuple and to store the result.',flags=FL,mods={'A':A,'G':G,'X':X,'Z':Z},edit=[('Z','        n * 5','        List.length [ G.g ( n, 2 ) 3, G.g ( n, 4 ) 5 ]')])
CASES['hashed_first']=dict(what='nobody hashes a result of G.g; X starts to.',flags=FL,mods={'A':A,'G':G,'X':X0,'Z':Z.replace('n * 5','List.length [ G.g ( 1, 2 ) n ]').replace('z n =\n','z n =\n')},edit=[('X','[ Hash.hashed (G.P n []) ]','[ Hash.hashed (G.g pr n), Hash.hashed (G.g pr (n + 1)) ]')])
