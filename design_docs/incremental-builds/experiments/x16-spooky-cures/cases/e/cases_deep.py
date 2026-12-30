import sys; sys.path[:0]=['/tmp/rel']
from h import main
CASES={}
M='''module M exposing (ev, od, viaP, viaQ)


ev : Int -> Int -> ( Int, Int )
ev n k =
    if n <= 0 then
        ( k, 0 )

    else
        od (n - 1) (k + 1)


od : Int -> Int -> ( Int, Int )
od n k =
    if n <= 0 then
        ( k, 1 )

    else
        ev (n - 1) (k + 2)


viaP : ( Int, Int ) -> Int -> Int
viaP p n =
    let
        ( a, b ) =
            p
    in
    if n <= 0 then
        a + b

    else
        viaQ p (n - 1)


viaQ : ( Int, Int ) -> Int -> Int
viaQ p n =
    let
        ( a, b ) =
            p
    in
    if n <= 0 then
        a - b

    else
        viaP p (n - 1)
'''
for D in (600000,900000,1300000,1800000,2400000):
    CASES[f'deep{D}']=dict(what='mutual recursion of depth %d'%D,mods={'A':main(['M'],'''
results : Int -> List String
results n =
    List.map String.fromInt
        [ List.sum (List.map Tuple.first [ M.ev (n + %d) 0, M.od n 1 ])
        , List.sum (List.map (\\p -> M.viaP p (%d + n)) [ ( 1, n ), ( n, 2 ) ])
        ]
'''%(D,D)),'M':M},edit=[('A','M.od n 1','M.od n 2')])
