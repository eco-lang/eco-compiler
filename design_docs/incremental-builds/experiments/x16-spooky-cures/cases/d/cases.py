MAIN='''
port module A exposing (main)
import B
import C
import Platform

port out : String -> Cmd msg

main : Program () Int ()
main =
    Platform.worker
        { init = \\_ -> ( 0, out (String.join "," (List.concatMap (\\f -> f 7) [ B.x, C.y ])) )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }
'''
C0='''
module C exposing (y)
y : Int -> List String
y n =
    go n []
go : Int -> List String -> List String
go n acc =
    if n <= 0 then acc
    else go (n - 1) (String.fromInt (n * 3) :: acc)
'''
B0=C0.replace('module C exposing (y)','module B exposing (x)').replace('y : Int','x : Int').replace('y n =','x n =').replace('n * 3','n')
CASES={}
# shared template helper: B uses (++) on lists; C starts to use it. B and C share no Elm function.
CASES['append']=({'B':B0.replace('    go n []\n','    go n [] ++ go (n + 1) [ "b" ]\n'),'C':C0},{'C':C0.replace('    go n []\n','    go n [] ++ go (n + 2) [ "c" ]\n')})
# second caller of a gc-leaf function H.g: solo stamp and unit membership of B.x's unit
H='''
module H exposing (g)
g : Int -> Int -> Int
g n acc =
    if n <= 0 then acc
    else if modBy 3 n == 0 then g (n - 1) (acc * 5 + n)
    else g (n - 2) (acc * 7 - n)
'''
CASES['solo']=({'H':H,'B':B0.replace('module B exposing (x)','module B exposing (x)\nimport H').replace('fromInt (n)','fromInt (H.g n 1)'),'C':C0},
  {'C':C0.replace('module C exposing (y)','module C exposing (y)\nimport H').replace('n * 3','H.g n 2')})
# veq: B compares records by value with (==) that goes to the marker; C starts to call Utils_equal directly, and the reverse
BV='''
module B exposing (x)
type alias R = { a : Int, b : Maybe String }
x : Int -> List String
x n =
    if mk n == mk (n + 1) then [ "eq" ] else [ "ne" ]
mk : Int -> R
mk n = if n > 100 then { a = n, b = Nothing } else { a = 3, b = Just (String.fromInt n) }
'''
CV=BV.replace('module B exposing (x)','module C exposing (y)').replace('x : Int','y : Int').replace('x n =','y n =')
CASES['veq']=({'B':B0,'C':C0},{'C':CV})
CASES['veq2']=({'B':BV,'C':C0},{'C':CV})
# veq: B compares by value with the inline marker; C starts to use (==) as a function value (declares the kernel function)
CEQ='''
module C exposing (y)
type T = P Int | Q String T
y : Int -> List String
y n =
    List.map2 (==) (mk n) (mk (n + 1)) |> List.map (\\b -> if b then "t" else "f")
mk : Int -> List T
mk n = if n <= 0 then [] else (if n > 3 then P n else Q (String.fromInt n) (P 1)) :: mk (n - 1)
'''
CASES['veq3']=({'B':BV,'C':CEQ.replace('List.map2 (==)','List.map2 (\\p q -> p == q)')},{'C':CEQ})

# (c) unwind licence: B and C.y both call the cons builder H.b directly; D.z starts to use H.b as a function value
H2='''
module H exposing (b)
b : Int -> Int -> List Int
b k n =
    if n <= 0 then [] else (n * k) :: b k (n - 1)
'''
BU='''
module B exposing (x)
import H
x : Int -> List String
x n =
    List.map String.fromInt (H.b 3 (n + 2))
'''
CU=BU.replace('module B exposing (x)','module C exposing (y)').replace('x : Int','y : Int').replace('x n =','y n =').replace('H.b 3 (n + 2)','H.b 4 n')
CUF=CU.replace('List.map String.fromInt (H.b 4 n)','List.concatMap (\\f -> List.map String.fromInt (f 4 n)) [ H.b, \\p q -> [ p, q ] ]')
CASES['unwind']=({'H':H2,'B':BU,'C':CU},{'C':CUF})
# (d) new indirect call shape: B makes a closure of a 3-argument function; C starts to call some unknown function with 3 arguments at once
BS='''
module B exposing (x)
x : Int -> List String
x n =
    List.map2 (\\f v -> f v) [ k n 1, k n 2 ] [ 5, 6 ] |> List.map String.fromInt
k : Int -> Int -> Int -> Int
k a b c = if a <= 0 then b * c else k (a - 1) (b + c) (c + 1)
'''
CS='''
module C exposing (y)
y : Int -> List String
y n =
    List.map (\\f -> String.fromInt (f n)) [ p n, q n ]
p : Int -> Int -> Int
p a b = if a <= 0 then b else p (a - 1) (b * 3 + a)
q : Int -> Int -> Int
q a b = if a <= 0 then b else q (a - 1) (b * 5 - a)
'''
CS3=CS.replace('(f n)','(f n 1)').replace('[ p n, q n ]','[ p, q ]')
CASES['shape']=({'B':BS,'C':CS},{'C':CS3})

BS2='''
module B exposing (x)
x : Int -> List String
x n =
    List.map (\\f -> f 5) [ k n, k (n + 1) ] |> List.map (\\g -> g 6) |> List.map String.fromInt
k : Int -> Int -> Int -> Int
k a b c = if a <= 0 then b * c else k (a - 1) (b + c) (c + 1)
'''
CASES['shape2']=({'B':BS2,'C':CS},{'C':CS3})
CFE='''
module C exposing (y)
y : Int -> List String
y n =
    if pick n == pick (n + 1) then [ "s" ] else [ "d" ]
pick : Int -> (Int -> Int)
pick n = if n > 3 then p n else p 4
p : Int -> Int -> Int
p a b = if a <= 0 then b else p (a - 1) (b * 3 + a)
'''
CASES['veq4']=({'B':BV,'C':CFE.replace('pick n == pick (n + 1)','pick n 1 == pick (n + 1) 1')},{'C':CFE})

KT='module K exposing (t)\n\nt : Int -> { a : Int, b : Int }\nt n =\n    let\n        p = if n > 10 then modBy 7 (n * 3) + 4 else if n > 5 then n * 9 - 2 else n * 5 + 11\n        q = if p > 10 then modBy 9 (p * 3) + 4 else if p > 3 then p * 9 - n else p * 5 + n\n        r = if q > 12 then modBy 5 (q * 3 + p) else if q > 6 then q * 2 - n else q * 7 + p\n    in\n    { a = p * r + q, b = q * r - p }\n'
KT3='module K exposing (t)\n\nt : Int -> { a : Int, b : Int, c : Int }\nt n =\n    let\n        p = if n > 10 then modBy 7 (n * 3) + 4 else if n > 5 then n * 9 - 2 else n * 5 + 11\n        q = if p > 10 then modBy 9 (p * 3) + 4 else if p > 3 then p * 9 - n else p * 5 + n\n        r = if q > 12 then modBy 5 (q * 3 + p) else if q > 6 then q * 2 - n else q * 7 + p\n    in\n    { a = p * r + q, b = q * r - p, c = r }\n'

HM='''
module H exposing (mk)
import K
mk : Int -> { u : Int, v : Int }
mk n =
    let
        i = K.t (n + 1)
        j = K.t (n * 2)
        p = if i.a > 10 then modBy 7 (n * 3) + 4 else if j.b > 5 then n * 9 - 2 else n * 5 + 11
        q = if p > 10 then modBy 9 (p * 3) + i.b else if p > 3 then p * 9 - j.a else p * 5 + n
    in
    { u = p * q + i.a, v = p - q * j.b }
'''
BM='''
module B exposing (x)
import H
import K
x : Int -> List String
x n =
    let
        r = H.mk n
        s = K.t (r.u - n)
    in
    [ String.fromInt (r.u + s.a), String.fromInt (r.v - s.b) ]
'''
CM=BM.replace('module B exposing (x)','module C exposing (y)').replace('x : Int','y : Int').replace('x n =','y n =')
CD='''
module C exposing (y)
import H
import K
import B
y : Int -> List String
y n =
    [ String.fromInt (H.mk (n + 5)).v, String.fromInt (K.t (n + 7)).a ]
'''
# D calls H.mk only (H.mk calls K.t); K.t's record grows by a field: budgets of K.t, H.mk change; H.mk's own text does not
CASES['budget']=({'K':KT,'H':HM,'B':BM.replace('        s = K.t (r.u - n)\n','        s = { a = n, b = r.v }\n').replace('import K\n',''),'C':CD},{'K':KT3})
# address/closure use of K.t in C: does B lose anything?
CASES['cover']=({'K':KT,'H':HM,'B':BM.replace('        s = K.t (r.u - n)\n','        s = { a = n, b = r.v }\n').replace('import K\n',''),'C':CD},
  {'C':CD.replace('[ String.fromInt (H.mk (n + 5)).v, String.fromInt (K.t (n + 7)).a ]','List.map (.v >> String.fromInt) (List.map H.mk [ n, n + 5 ]) ++ [ String.fromInt (K.t (n + 7)).a ]')})

KL='''
module K exposing (t)
t : Int -> { a : Int, b : List Int }
t n =
    let
        p = if n > 10 then modBy 7 (n * 3) + 4 else if n > 5 then n * 9 - 2 else n * 5 + 11
        q = if p > 10 then modBy 9 (p * 3) + 4 else if p > 3 then p * 9 - n else p * 5 + n
        r = if q > 12 then modBy 5 (q * 3 + p) else if q > 6 then q * 2 - n else q * 7 + p
    in
    { a = p * r + q, b = [ q * r - p ] }
'''
HL=HM.replace('i.b','i.a * 3').replace('j.b','j.a')
BL=BM.replace('        s = K.t (r.u - n)\n','        s = { a = n, b = r.v }\n').replace('import K\n','')
CL=CD
CASES['budget2']=({'K':KL,'H':HL,'B':BL,'C':CL},{'K':KL.replace('[ q * r - p ]','[ q * r - p, r ]')})
# gc-leaf at a distance: B.x -> H.f -> K.g; K.g starts to allocate
KG='''
module K exposing (g)
g : Int -> Int -> Int
g n acc =
    if n <= 0 then acc
    else if modBy 3 n == 0 then g (n - 1) (acc * 5 + n)
    else g (n - 2) (acc * 7 - n)
'''
HG='''
module H exposing (f)
import K
f : Int -> Int -> Int
f n acc =
    if n <= 1 then K.g n acc
    else if modBy 4 n == 0 then f (n - 1) (acc + K.g n 2)
    else f (n - 2) (acc * 3 + K.g (modBy 10 acc) n)
'''
BG='''
module B exposing (x)
import H
x : Int -> List String
x n =
    go n []
go : Int -> List String -> List String
go n acc =
    if n <= 0 then acc
    else go (n - 1) (String.fromInt (modBy 100 (H.f n 3) + List.length acc) :: acc)
'''
CG='''
module C exposing (y)
import H
import K
y : Int -> List String
y n =
    [ String.fromInt (H.f n 4), String.fromInt (K.g n 6) ]
'''
CASES['leaf']=({'K':KG,'H':HG,'B':BG,'C':CG},{'K':KG.replace('if n <= 0 then acc','if n <= 0 then acc + String.length (String.fromInt acc)')})
CASES['import']=({'K':KG,'H':HG,'B':BG,'C':CG},{'K':KG.replace('acc * 5','acc * 11')})
CASES['blank']=({'B':B0,'C':C0},{'C':C0.replace('y : Int','\n{-| doc -}\n\n\ny : Int')})
CASES['literal']=({'B':B0,'C':C0},{'C':C0.replace('String.fromInt (n * 3) :: acc','"zz" :: acc')})

HB='''
module H exposing (g)
g : Int -> Int -> Int
g n acc =
    let
        a0 = n + acc
        a1 = if modBy 3 a0 == 1 then a0 * 5 + n else a0 - acc * 6
        a2 = if modBy 4 a1 == 2 then a1 * 7 + n else a1 - acc * 7
        a3 = if modBy 5 a2 == 0 then a2 * 9 + n else a2 - acc * 8
        a4 = if modBy 6 a3 == 1 then a3 * 11 + n else a3 - acc * 9
        a5 = if modBy 7 a4 == 2 then a4 * 13 + n else a4 - acc * 10
        a6 = if modBy 8 a5 == 0 then a5 * 15 + n else a5 - acc * 11
        a7 = if modBy 9 a6 == 1 then a6 * 17 + n else a6 - acc * 12
        a8 = if modBy 10 a7 == 2 then a7 * 19 + n else a7 - acc * 13
        a9 = if modBy 11 a8 == 0 then a8 * 21 + n else a8 - acc * 14
        a10 = if modBy 12 a9 == 1 then a9 * 23 + n else a9 - acc * 15
    in
    a10 + a3 * a7
'''
BB=B0.replace('module B exposing (x)','module B exposing (x)\nimport H').replace('fromInt (n)','fromInt (H.g n 1)')
CASES['solo2']=({'H':HB,'B':BB,'C':C0},{'C':C0.replace('module C exposing (y)','module C exposing (y)\nimport H').replace('n * 3','H.g n 2')})

HP='''
module H exposing (mk)
mk : String -> Int -> { u : Int, v : String, w : Int }
mk s n =
    let
        p = if n > 10 then modBy 7 (n * 3) + 4 else if n > 5 then n * 9 - 2 else n * 5 + 11
        q = if p > 10 then modBy 9 (p * 3) + n else if p > 3 then p * 9 - n else p * 5 + n
        r = if q > 12 then modBy 5 (q * 3 + p) else if q > 6 then q * 2 - n else q * 7 + p
    in
    { u = p * q + r, v = s, w = r - q }
'''
BP='''
module B exposing (x)
import H
x : Int -> List String
x n =
    let
        r = H.mk "b" n
        s = H.mk r.v (r.u - n)
    in
    [ String.fromInt (r.w + s.u), s.v ]
'''
CP='''
module C exposing (y)
import H
y : Int -> List String
y n =
    each (\\k -> H.mk (String.fromInt n) k) [ 1, n ]
each : (Int -> { u : Int, v : String, w : Int }) -> List Int -> List String
each f xs =
    case xs of
        [] -> []
        z :: zs -> (f z).v :: String.fromInt (f (z + 1)).u :: each f zs
'''.replace('\\\\','\\')
CASES['mismatch']=({'H':HP,'B':BP,'C':CP},{'C':CP.replace('(\\k -> H.mk (String.fromInt n) k)','(H.mk (String.fromInt n))')})
