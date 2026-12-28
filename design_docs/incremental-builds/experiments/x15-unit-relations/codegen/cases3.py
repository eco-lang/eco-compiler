import sys; sys.path[:0]=['/tmp/rel','/tmp/rel/codegen']
from h import main
from cases2 import AXZ,Z,zed
CASES={}
F='''module F exposing (f)


f : ( Int, Int ) -> Int -> ( Int, Int )
f pr k =
    let
        ( a, b ) =
            pr
    in
    if k <= 0 then
        ( b, a )

    else
        ( f3 [ ( b, a * 3 ), ( k, k ) ] (k - 1), a )


f3 : List ( Int, Int ) -> Int -> Int
f3 xs k =
    case xs of
        [] ->
            k

        p :: _ ->
            List.length [ f p (k - 1) ] + k
'''
X='module X exposing (x)\n\nimport F\n\n\nx : Int -> List ( Int, Int )\nx n =\n    [ F.f ( n, 1 ) 4, F.f ( n, 2 ) 5 ]\n'
CASES['psplit_lost2']=dict(what='(i) X passes new tuples to F.f and stores the results; Z starts to take a result of F.f apart in a let.',mods={'A':AXZ,'F':F,'Z':Z,'X':X},edit=zed('F.f ( n, 9 ) 3'))
one=main(['X'],'''
results : Int -> List String
results n =
    List.map String.fromInt (X.x n)
''')
CASES['lambda_ord2']=dict(what='the edit puts another closure in front of the one X maps with; List.map is in elm/core.',mods={'A':one,'X':'module X exposing (x)\n\n\nx : Int -> List Int\nx n =\n    let\n        w =\n            List.length [ n, 2 ] * n\n    in\n    List.map (\\v -> v * w + n) (List.range 1 n)\n'},edit=[('X','            List.length [ n, 2 ] * n','            List.foldl (\\y s -> y + s * n) 0 [ n, 2 ]')])
CASES['capture_sig']=dict(what='the lambda M gives to V.app captures a function; the edit changes which one.',mods={'A':main(['M'],'''
results : Int -> List String
results n =
    List.map String.fromInt (M.m n)
'''),'M':'''module M exposing (m)

import V


m : Int -> List Int
m n =
    V.app (mk (if n > 3 then g1 else g2) n) n


mk : (Int -> Int) -> Int -> Int -> Int
mk h n =
    if n > 1000 then
        mk h (n - 1)

    else
        \\v -> h v + n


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
''','V':'module V exposing (app)\n\n\napp : (Int -> Int) -> Int -> List Int\napp f n =\n    if n <= 0 then\n        []\n\n    else\n        f n :: app f (n - 1)\n'},edit=[('M','then g1 else g2','then g1 else g3')])
tcb='module G exposing (g)\n\n\ng : Int -> ( Int, Int )\ng a =\n    if a > 1000 then\n        g (a - 7)\n\n    else\n        ( a, a + 1 )\n'
CASES['tmpl_cb']=dict(what='X maps G.g over a list; Z starts to take a result of G.g apart in a let. X does not call G.g.',mods={'A':AXZ,'G':tcb,'Z':Z.replace('import F','import G'),'X':'module X exposing (x)\n\nimport G\n\n\nx : Int -> List ( Int, Int )\nx n =\n    List.map G.g (List.range 1 n)\n'},edit=zed('G.g n'))
CASES['bytes_other']=dict(what='X calls Bytes.encode and also a small function S.s that has nothing to do with it; S.s changes.',mods={'A':main(['X'],'''
results : Int -> List String
results n =
    List.map String.fromInt (X.x n)
'''),'S':'module S exposing (s)\n\nimport S2\n\n\ns : Int -> List Int\ns n =\n    [ S2.t n, n * 3, n * 4, n * 5, n * 6, n * 7, n * 8, n * 9, n * 10, n * 11, n * 12, n * 13 ]\n','S2':'module S2 exposing (t)\n\n\nt : Int -> Int\nt n =\n    (n + 1) * (n + 2) * (n + 3) * (n + 4) * (n + 5) * (n + 6) * (n + 7) * (n + 8) * (n + 9) * (n + 10) * (n + 11)\n','X':'module X exposing (x)\n\nimport Bytes\nimport Bytes.Encode as E\nimport S\n\n\nx : Int -> List Int\nx n =\n    if n > 1000 then\n        x (n - 1)\n\n    else\n        Bytes.width (E.encode (E.sequence [ E.unsignedInt8 n, E.unsignedInt8 3 ])) :: S.s n\n'},edit=[('S2','(n + 11)','(n + 12)')],deps={'elm/bytes':'1.0.8'})
CASES['string_inline']=dict(what='a string constant of K changes; X uses it.',mods={'A':main(['X'],'\nresults : Int -> List String\nresults n =\n    X.x n\n'),'K':'module K exposing (k)\n\n\nk : String\nk =\n    "abc"\n','X':'module X exposing (x)\n\nimport K\n\n\nx : Int -> List String\nx n =\n    if n > 1000 then\n        x (n - 1)\n\n    else\n        [ K.k, String.fromInt n ]\n'},edit=[('K','"abc"','"abcd"')])
CASES['alias_target']=dict(what='K.size is an alias of J.big; the edit makes it an equal value that is not an alias. X uses K.size.',mods={'A':one,'J':'module J exposing (big)\n\n\nbig : List Int\nbig =\n    List.range 1 9\n','K':'module K exposing (size)\n\nimport J\n\n\nsize : List Int\nsize =\n    J.big\n','X':'module X exposing (x)\n\nimport K\n\n\nx : Int -> List Int\nx n =\n    if n > 1000 then\n        x (n - 1)\n\n    else\n        n :: K.size\n'},edit=[('K','    J.big','    List.reverse J.big')])
CASES['caf_owner']=dict(what='X.run is a partial application computed once; its _caf spec goes where X.run goes.',mods={'A':one.replace('X.x n','X.run n n'),'X':'module X exposing (run)\n\n\nrun : Int -> Int -> List Int\nrun =\n    let\n        t =\n            List.length (List.range 1 40)\n    in\n    if t > 3 then\n        \\a b -> [ a, b, t ]\n\n    else\n        \\a b -> [ a ]\n'},edit=[('X','1 40','1 41')])
S1=main(['X','Y'],'\nresults : Int -> List String\nresults n =\n    List.map String.fromInt (X.x n ++ Y.y n)\n')
rec=lambda nm,f:'module %s exposing (%s)\n\n\n%s : Int -> List Int\n%s n =\n    if n > 1000 then\n        %s (n - 1)\n\n    else\n        List.map .%s [ { aa = n, bb = 2, cc = 3 }, { aa = 3, bb = n, cc = 4 } ]\n'%(nm.upper(),nm,nm,nm,nm,f)
CASES['accessor']=dict(what='Y starts to use the accessor .cc instead of .bb; X uses .aa.',mods={'A':S1,'X':rec('x','aa'),'Y':rec('y','bb')},edit=[('Y','List.map .bb','List.map .cc')])
CASES['single2multi_dev']=dict(CASES['string_inline'],what='development mode: string constant',flags=[])
