import sys
sys.path.insert(0,'/tmp/rel')
from h import main
CASES={}
G='''module G exposing (each)


each : (a -> b) -> List a -> List b
each f xs =
    case xs of
        [] ->
            []

        x :: rest ->
            f x :: each f rest
'''
B='''module B exposing (b)

import G


b : Int -> List Int -> List Int
b n xs =
    if n > 1000 then
        []

    else
        go n xs


go : Int -> List Int -> List Int
go n xs =
    let
        k =
            n * 3
    in
    List.foldr (\\x acc -> (x + k) :: acc) [] (G.each (\\y -> y * n + 1) xs)
'''
C='''module C exposing (c)

import G


c : Int -> List Int -> List Int
c n xs =
    List.foldr (\\x acc -> (x - n) :: acc) [] (G.each (\\y -> y - n * 2) xs)
'''
A=main(['B','C'],'''
results : Int -> List String
results n =
    List.map String.fromInt (B.b n (C.c n [ 1, 2, n ]))
''')
base={'A':A,'B':B,'C':C,'G':G}
def add(n,what,edit,mods=base,**k): CASES[n]=dict(what=what,mods=mods,edit=edit,**k)
add('lamedit','control: change only a constant inside the lambda of B.go',[('B','y * n + 1','y * n + 2')])
add('rename','rename private B.go to B.gone',[('B','        go n xs','        gone n xs'),('B','go : Int','gone : Int'),('B','\ngo n xs =','\ngone n xs =')])
add('laminsert','an earlier lambda is inserted in B.go',[('B','(G.each (\\y','(G.each (\\y'),('B','    List.foldr (\\x acc','    List.foldr (\\x acc'),('B','(\\x acc -> (x + k) :: acc) []','(\\x acc -> (x + k) :: acc) (List.foldl (\\q w -> q :: w) [] [])')])
add('letwrap','the call of B.go is wrapped in one more let',[('B','    List.foldr (\\x acc -> (x + k) :: acc) [] (G.each (\\y -> y * n + 1) xs)\n','    let\n        r =\n            List.foldr (\\x acc -> (x + k) :: acc) [] (G.each (\\y -> y * n + 1) xs)\n    in\n    r\n')])
add('qual','B.go gets one more (unused) Bool parameter: lambda text unchanged',[('B','        go n xs','        go True n xs'),('B','go : Int','go : Bool -> Int'),('B','\ngo n xs =','\ngo _ n xs =')])
add('deflambda','a private function with a lambda is added to B before go',[('B','\ngo : Int','\nother : List Int -> List Int\nother xs =\n    List.map (\\z -> z + 1) xs\n\n\ngo : Int')])
# captured function-valued local renamed
B2='''module B exposing (b)

import G


b : Int -> List Int -> List Int
b n xs =
    if n > 1000 then
        []

    else
        go (\\q -> q + n) (\\r -> r * n) xs


go : (Int -> Int) -> (Int -> Int) -> List Int -> List Int
go fun gun xs =
    List.concatMap (\\i -> if i > 90 then [] else G.each (\\y -> fun y + gun y) xs) xs
'''
m2=dict(base,B=B2)
add('caprename','the captured function parameter fun of B.go is renamed',[('B','go fun gun','go fan gun'),('B','fun y','fan y')],mods=m2)
# same ctor name
D='''module B exposing (b)


type Box
    = Wrap (Int -> Int)
    | Nope


b : Int -> List Int -> List Int
b n xs =
    List.map (run (mk n)) xs


mk : Int -> Box
mk n =
    if n > 3 then
        Wrap (\\y -> y + n)

    else
        Nope


run : Box -> Int -> Int
run box x =
    case box of
        Wrap f ->
            f x

        Nope ->
            x
'''
E=D.replace('module B exposing (b)','module C exposing (c)').replace('\nb : Int','\nc : Int').replace('\nb n xs','\nc n xs').replace('y + n','y - n')
m3={'A':A,'B':D,'C':E}
add('ctorname','unrelated modules B and C each have a type with ctor Wrap; B renames its ctor',[('B','    = Wrap (Int','    = Wrup (Int'),('B','        Wrap (\\y','        Wrup (\\y'),('B','        Wrap f ->','        Wrup f ->')],mods=m3)
add('ctorlam','same modules: B passes a second function into its Wrap',[('B','        Nope\n\n\nrun','        Wrap (\\w -> w * 7)\n\n\nrun')],mods=m3)
# union decl tyvar name
T='''module T exposing (T(..), val)


type T a
    = One a
    | Two a a


val : T Int -> Int
val t =
    case t of
        One x ->
            x

        Two x y ->
            x + y
'''
U='''module B exposing (b)

import T exposing (T(..))


b : Int -> List Int -> List Int
b n xs =
    List.map (\\x -> f (One (x + n))) xs


f : T Int -> Int
f t =
    case t of
        One x ->
            x

        _ ->
            0
'''
AT=main(['B','T'],'''
results : Int -> List String
results n =
    List.map String.fromInt (T.val (T.Two n 3) :: B.b n [ 1, 2, n ])
''')
m4={'A':AT,'B':U,'T':T}
add('tyvar','rename the type variable of T',[('T','type T a','type T e'),('T','    = One a','    = One e'),('T','    | Two a a','    | Two e e')],mods=m4)
add('addctor','add a constructor at the end of T',[('T','    | Two a a','    | Two a a\n    | Three a a a'),('T','            x + y\n','            x + y\n\n        Three x _ _ ->\n            x\n')],mods=m4)
# generic consumer of a type with a function in a ctor: ctor rows (same ctor, two users)
K='''module K exposing (Box(..), run)


type Box
    = Wrap (Int -> Int)
    | Nope


run : Box -> Int -> Int
run box x =
    case box of
        Wrap f ->
            f x

        Nope ->
            x
'''
def user(m,f,op): return '''module %s exposing (%s)

import K exposing (Box(..))


%s : Int -> List Int -> List Int
%s n xs =
    List.map (K.run (mk n)) xs


mk : Int -> Box
mk n =
    if n > 3 then
        Wrap (\\y -> y %s n)

    else
        Nope
'''%(m,f,f,f,op)
m5={'A':A,'B':user('B','b','+'),'C':user('C','c','-'),'K':K}
add('ctorrows','B and C both build K.Wrap; B gets a second lambda in it',[('B','        Nope','        Wrap (\\w -> w * 7)')],mods=m5)
add('ctorrowsnone','B stops building K.Wrap at all',[('B','        Wrap (\\y -> y + n)','        Nope')],mods=m5)
# merge: two requesters, converge by settles? named function passed
F='''module F exposing (inc)


inc : Int -> Int
inc x =
    if x > 100 then
        x

    else
        inc (x + 60)
'''
def req(m,f,arg='F.inc'): return '''module %s exposing (%s)

import F
import G


%s : Int -> List Int -> List Int
%s n xs =
    G.each %s (n :: xs)
'''%(m,f,f,f,arg)
m6={'A':A,'B':req('B','b'),'C':req('C','c'),'F':F,'G':G}
add('sharedspec','B and C share one instance G.each F.inc; B stops asking for it',[('B','G.each F.inc','G.each (\\q -> q + 1)')],mods=m6)
add('kernelalias','a new alias of a kernel cannot be written by a user; use a new package import (Bitwise) in B',[('B','import G\n','import Bitwise\nimport G\n'),('B','y * n + 1','Bitwise.and y n + 1')])
VB='''module B exposing (b)


type Box
    = Wrap (Int -> Int)
    | Nope


b : Int -> List Int -> List Int
b n xs =
    List.map (run n) (List.map Wrap [])


run : Int -> Box -> Int
run x box =
    case box of
        Wrap f ->
            f x

        Nope ->
            x
'''
m7={'A':A,'B':VB,'C':E}
R=[('C','(mk n)','(nk n)'),('C','\nmk :','\nnk :'),('C','\nmk n','\nnk n')]
add('varctor','B: Wrap mapped over []; unrelated C has its own Wrap with a lambda; C renames the function that holds the lambda',R,mods=m7)
add('varctor2','same; C renames its ctor so that the bare name is no longer shared',[('C','    = Wrap (Int','    = Wrup (Int'),('C','        Wrap (\\y','        Wrup (\\y'),('C','        Wrap f ->','        Wrup f ->')],mods=m7)
# same, B's ctor called with an unresolved param
VB2=VB.replace('(List.map Wrap [])','(List.map (\\f -> Wrap f) [])')
add('varctor3','as varctor, with the ctor applied to an unresolved function (marked row)',R,mods=dict(m7,B=VB2))
# unfilled arrows: Wrap applied to a value from an empty container
VB3='''module B exposing (b)


type Box
    = Wrap (Maybe (Int -> Int)) Int
    | Nope


b : Int -> List Int -> List Int
b n xs =
    List.map (run n) (List.map (Wrap Nothing) xs)


run : Int -> Box -> Int
run x box =
    case box of
        Wrap (Just f) k ->
            f (x + k)

        Wrap Nothing k ->
            k

        Nope ->
            x
'''
VC3='''module C exposing (c)


type Box
    = Wrap (Maybe (Int -> Int)) Int
    | Nope


c : Int -> List Int -> List Int
c n xs =
    List.map (run n) (List.map (mk n) xs)


mk : Int -> Int -> Box
mk n i =
    if n > 3 then
        Wrap (Just (\\y -> y - n)) i

    else
        Nope


run : Int -> Box -> Int
run x box =
    case box of
        Wrap (Just f) k ->
            f (x + k)

        Wrap Nothing k ->
            k

        Nope ->
            x
'''
R3=[('C','(mk n)','(nk n)'),('C','\nmk :','\nnk :'),('C','\nmk n','\nnk n')]
m8={'A':A,'B':VB3,'C':VC3}
add('varctor4','B: Wrap Nothing; unrelated C has its own Wrap with a lambda; C renames the function with the lambda',R3,mods=m8)
add('varctor5','same; C renames its ctor',[('C','    = Wrap (M','    = Wrup (M'),('C','        Wrap (Just (\\y','        Wrup (Just (\\y'),('C','        Wrap (Just f','        Wrup (Just f'),('C','        Wrap Nothing k','        Wrup Nothing k')],mods=m8)
VB6=VB.replace('(List.map Wrap [])','(List.map (if n > 5 then Wrap else (\\_ -> Nope)) [])')
m9={'A':A,'B':VB6,'C':E}
add('varctor6','B: Wrap only as a value, never applied; unrelated C has its own Wrap with a lambda; C renames the function with the lambda',R,mods=m9)
add('varctor7','same; C renames its ctor',CASES['varctor2']['edit'],mods=m9)
VB8=VB.replace('(List.map Wrap [])','(List.map (mk2 (Wrap)) [])').replace('\nrun :','\nmk2 : ((Int -> Int) -> Box) -> (Int -> Int) -> Box\nmk2 w f =\n    if f 1 > 2 then w f else Nope\n\n\nrun :')
add('varctor8','B: Wrap passed to a function that applies it',R,mods={'A':A,'B':VB8,'C':E})
TOPB='''module B exposing (b)

import K exposing (Box(..))


b : Int -> List Int -> List Int
b n xs =
    List.map (K.run (mk2 Wrap (if n > 7 then abs else negate))) xs


mk2 : ((Int -> Int) -> Box) -> (Int -> Int) -> Box
mk2 w f =
    if f 1 > 2 then
        w f

    else
        Nope
'''
REFB='''module B exposing (b)

import K exposing (Box(..))


b : Int -> List Int -> List Int
b n xs =
    List.map (\\q -> K.run q n) (List.map (if n > 5 then Wrap else (\\_ -> Nope)) [])
'''
add('ctortop','K.Wrap: B has a row of it with an unknown function, C has one with a lambda; C renames its function',R,mods=dict(m5,B=TOPB))
add('merge1','K.Wrap: B only refers to it as a value, C applies it to a lambda: the two specs become equal and merge; C renames its function',R,mods=dict(m5,B=REFB))
add('merge2','same; C gets a second lambda in K.Wrap: no longer equal',[('C','        Nope','        Wrap (\\w -> w * 7)')],mods=dict(m5,B=REFB))
# result settle through shared member
P='''module P exposing (twice)


twice : (Int -> Int -> Int) -> List Int -> List Int
twice f xs =
    case xs of
        [] ->
            []

        x :: rest ->
            f x (x + 1) :: twice f rest
'''
PB='''module B exposing (b, adder)

import P


b : Int -> List Int -> List Int
b n xs =
    P.twice (adder n) xs


adder : Int -> Int -> Int -> Int
adder n x =
    if x > n then
        \\y -> y + n

    else
        \\y -> y * x
'''
PC='''module C exposing (c)

import P


c : Int -> List Int -> List Int
c n xs =
    P.twice (\\p q -> p * q - n) xs
'''
add('resultlam','B.adder returns lambdas; P.twice applies them. B renames nothing but adds a third returned lambda',[('B','    else\n','    else if x > 50 then\n        \\y -> y - 3\n\n    else\n')],mods={'A':A,'B':PB,'C':PC,'P':P})
REFB2='''module B exposing (b)

import K exposing (Box(..))


b : Int -> List Int -> List Int
b n xs =
    count [ Wrap ] n :: xs


count : List ((Int -> Int) -> Box) -> Int -> Int
count ws n =
    case ws of
        [] ->
            n

        _ :: rest ->
            count rest (n + 1)
'''
add('merge3','B only stores K.Wrap in a list, C applies it: do the two specs merge? C renames its function',R,mods=dict(m5,B=REFB2))
add('merge4','same; C gets a second lambda in K.Wrap: the class splits',[('C','        Nope','        Wrap (\\w -> w * 7)')],mods=dict(m5,B=REFB2))
add('merge5','same; C no longer builds K.Wrap: the class has one user',[('C','        Wrap (\\y -> y - n)','        Nope')],mods=dict(m5,B=REFB2))
LK='''module K exposing (loopk)


loopk : (Int -> Int) -> Int -> Int
loopk k n =
    if n <= 0 then
        k 0

    else
        loopk (\\x -> k x + n) (n - 1)
'''
def lu(m,f,op): return '''module %s exposing (%s)

import K


%s : Int -> List Int -> List Int
%s n xs =
    List.map (mk n) xs


mk : Int -> Int -> Int
mk n i =
    K.loopk (\\y -> y %s n) i
'''%(m,f,f,f,op)
m10={'A':A,'B':lu('B','b','+'),'C':lu('C','c','-'),'K':LK}
add('mutie','B and C both call the continuation-building K.loopk; C renames the function that holds its lambda',R,mods=m10)
add('mutie2','same; C stops calling K.loopk',[('C','    K.loopk (\\y -> y - n) i','    i - n')],mods=m10)
# polymorphic number / same instance without lambdas: control for unrelated requesters
S='''module S exposing (size)


size : List a -> Int
size xs =
    case xs of
        [] ->
            0

        _ :: rest ->
            1 + size rest
'''
def su(m,f,t): return '''module %s exposing (%s)

import S


%s : Int -> List Int -> List Int
%s n xs =
    S.size (List.repeat n %s) :: xs
'''%(m,f,f,f,t)
m11={'A':A,'B':su('B','b','"x"'),'C':su('C','c','"y"'),'S':S}
add('nolam','B and C share S.size @ String (no lambda in the key); C changes the type it asks for',[('C','"y"','1.5')],mods=m11)
add('nolam2','same; C renames nothing, B unchanged: C stops using S.size',[('C','S.size (List.repeat n "y")','n'),('C','import S\n','')],mods=m11)
# accessors
AC='''module %s exposing (%s)

import G


%s : Int -> List Int -> List Int
%s n xs =
    G.each .%s [ { %s = n, z%s = xs } ]
'''
m12={'A':A,'B':AC%('B','b','b','b','aa','aa','b'),'C':AC%('C','c','c','c','cc','cc','c'),'G':G}
add('accessor','B and C use record accessors as values; C renames its field',[('C','.cc [ { cc =','.dd [ { dd =')],mods=m12)
# local function renamed / let-bound helper name
B4=B.replace('''    let
        k =
            n * 3
    in
    List.foldr (\\x acc -> (x + k) :: acc) [] (G.each (\\y -> y * n + 1) xs)''','''    let
        help y =
            y * n + 1
    in
    G.each help xs''')
add('letname','the let-bound function passed to G.each is renamed',[('B','        help y =','        hulp y ='),('B','G.each help xs','G.each hulp xs')],mods=dict(base,B=B4))
add('comment','control: a lambda argument name is changed (y -> yy) inside the lambda',[('B','(\\y -> y * n + 1)','(\\yy -> yy * n + 1)')])
add('retype','the element type of B.go changes from the lambda text unchanged: argument order swapped',[('B','        go n xs','        go xs n'),('B','go : Int -> List Int','go : List Int -> Int'),('B','\ngo n xs =','\ngo xs n =')])
SG='''module C exposing (mkAdd)


mkAdd : Int -> Int -> Int
mkAdd n =
    if n > 3 then
        \\y -> y + n

    else
        \\y -> y * n
'''
SB='''module B exposing (b)

import C
import G


b : Int -> List Int -> List Int
b n xs =
    G.each (C.mkAdd n) xs
'''
SA=main(['B'],'''
results : Int -> List String
results n =
    List.map String.fromInt (B.b n [ 1, 2, n ])
''')
m13={'A':SA,'B':SB,'C':SG,'G':G}
add('sigord','C.mkAdd returns one of two lambdas; an unrelated lambda is inserted before them. B only calls it',[('C','    if n > 3 then','    if List.length (List.filter (\\z -> z > n) [ n, 4 ]) > 0 then')],mods=m13)
add('sigbody','control: only the body of the returned lambda changes',[('C','y + n','y + n + 1')],mods=m13)
add('devrename','rename B.go in development mode',CASES['rename']['edit'],flags=[])
add('devlaminsert','lambda inserted in B.go in development mode',CASES['laminsert']['edit'],flags=[])
# third module contaminates the cell of the bare name
VD='''module D exposing (d)


type Other
    = Wrap (Int -> Int)
    | None


d : Int -> List Int -> List Int
d n xs =
    List.map (run n) (List.map (\\f -> Wrap f) (funs n)) ++ xs


funs : Int -> List (Int -> Int)
funs n =
    []


run : Int -> Other -> Int
run x o =
    case o of
        Wrap f ->
            f x

        None ->
            x
'''
AD=main(['B','C','D'],'''
results : Int -> List String
results n =
    List.map String.fromInt (B.b n (C.c n (D.d n [ 1, 2, n ])))
''')
m14={'A':AD,'B':VB6,'C':E,'D':VD}
add('contam','three unrelated modules with a ctor Wrap; D has an unknown function in its Wrap. D renames its ctor',[('D','    = Wrap (Int','    = Wrop (Int'),('D','-> Wrap f)','-> Wrop f)'),('D','        Wrap f ->','        Wrop f ->')],mods=m14)
for _i in 'pqrstuvw':
    _n='m'+_i
    add('mergeflip_'+_i,'as mutie: C renames mk to '+_n+' (which requester stands for the merged K.loopk?)',[('C','(mk n)','(%s n)'%_n),('C','\nmk :','\n%s :'%_n),('C','\nmk n','\n%s n'%_n)],mods=m10)
add('mergeleave','as mutie: B, whose spec stands for the class, stops calling K.loopk',[('B','    K.loopk (\\y -> y + n) i','    i + n')],mods=m10)
LK2=LK.replace('''        k 0
''','''        k (List.length (List.map k [ n, 2 ]))
''')
add('mergeleave2','as mergeleave; K.loopk also passes its continuation to List.map',[('B','    K.loopk (\\y -> y + n) i','    i + n')],mods=dict(m10,K=LK2))
add('mergeleave3','as mergeleave2, but C is the one that stops',[('C','    K.loopk (\\y -> y - n) i','    i - n')],mods=dict(m10,K=LK2))
add('var0','an unused function with a number variable is added to A, the first module by name',[('A','\nresults :','\naa : number -> number\naa x =\n    x + 1\n\n\nresults :')])
add('var0b','control: the same with an ordinary variable',[('A','\nresults :','\naa : a -> a\naa x =\n    x\n\n\nresults :')])
add('var0c','the same number function is added to C',[('C','\nc :','\naa : number -> number\naa x =\n    x + 1\n\n\nc :')])
RV='''module B exposing (b)

import S


b : Int -> List Int -> List Int
b n xs =
    S.size [] :: S.size (List.repeat n Nothing) :: S.size (List.repeat n (\\x -> x)) :: xs
'''
m15={'A':A,'B':RV,'C':C,'G':G,'S':S}
add('var0far','as var0, with a module B whose specs keep an unfixed type variable',CASES['var0']['edit'],mods=m15)
AF=A.replace('\nresults :','\naa : a -> a\naa x =\n    x\n\n\nresults :')
add('var0far2','the unused function of A gets the type number -> number instead of a -> a',[('A','aa : a -> a','aa : number -> number'),('A','aa x =\n    x','aa x =\n    x + 1')],mods=dict(m15,A=AF))
RUNA='''port module A exposing (main)

import Platform


port out : String -> Cmd msg


main : Program () Int ()
main =
    Platform.worker
        { init = \\_ -> ( 1, out (Debug.log "sent" (String.fromInt 12345 ++ "abc")) )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }
'''
add('var0run','var0 as a program that runs without flags',[('A','\nmain : P','\naa : number -> number\naa x =\n    x + 1\n\n\nmain : P')],mods={'A':RUNA},flags=['--optimize','--debug'])
