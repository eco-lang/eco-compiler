import sys; sys.path.insert(0,'/tmp/rel')
from h import main
CASES={}
def F(name,fn='f',k=1): return f'module {name} exposing ({fn})\n\n\n{fn} : Int -> Int\n{fn} n =\n    if n <= 0 then\n        {k}\n\n    else\n        {fn} (n - 1) * {k} + n\n'
B4={q:F(q,'f',i+2) for i,q in enumerate(['B','C','D','E'])}
LST=dict(B4,A=main(['B','C','D','E'],'''
fns : List (Int -> Int)
fns =
    [ B.f, C.f, D.f, E.f ]


results : Int -> List String
results n =
    List.map (\\g -> String.fromInt (g n)) fns
'''))
CASES['list1']=dict(what='A lists B.f, C.f, D.f, E.f. The edit adds an alias to B.f (B.f = fi).',mods=LST,edit=[('B','f : Int -> Int\nf n','f : Int -> Int\nf =\n    fi\n\n\nfi : Int -> Int\nfi n')])
CASES['list1r']=dict(what='same list, B.f is renamed B.ff',mods=LST,edit=[('B',LST['B'],LST['B'].replace('f :','ff :').replace('f n =','ff n =').replace('(f)','(ff)').replace(' f (n',' ff (n')),('A','B.f','B.ff')])
CASES['list3']=dict(what='same list, D.f gets the alias (3rd)',mods=LST,edit=[('D','f : Int -> Int\nf n','f : Int -> Int\nf =\n    fi\n\n\nfi : Int -> Int\nfi n')])
CASES['listswap']=dict(what='same list, order changed in A',mods=LST,edit=[('A','B.f, C.f, D.f, E.f','E.f, D.f, C.f, B.f')])
IFS=dict(B4,A=main(['B','C','D','E'],'''
pick : Int -> Int -> Int
pick n =
    if n > 5 then
        B.f

    else if n > 3 then
        C.f

    else
        D.f


results : Int -> List String
results n =
    [ String.fromInt (pick n (n + 1)), String.fromInt (E.f n) ]
'''))
CASES['if1']=dict(what='A.pick returns B.f or C.f or D.f; B.f = fi',mods=IFS,edit=[('B','f : Int -> Int\nf n','f : Int -> Int\nf =\n    fi\n\n\nfi : Int -> Int\nfi n')])
LO=dict(B='''module B exposing (go)

import C


go : Int -> List Int -> Int
go n xs =
    C.app (\\k -> k + n) 4 + List.length (List.filter (\\x -> modBy 3 x == 1) xs)
''',C='''module C exposing (app)


app : (Int -> Int) -> Int -> Int
app f x =
    f (x + 1)
''',A=main(['B'],'''
results : Int -> List String
results n =
    [ String.fromInt (B.go n (List.range 1 n)) ]
'''))
CASES['lamord']=dict(what='C.app grows and is no longer inlined in B.go, so B.go keeps the lambda it passes to C.app; B.go also passes a later lambda to List.filter',mods=LO,edit=[('C','    f (x + 1)','    if x > 100 then\n        f (x * x * x) + f (x - 7) * 13\n\n    else if x < -100 then\n        f (x * 3 - 1) + 17 * f (x // 5)\n\n    else\n        f (x + 1)')])
# bucket: elm/core:List gets more than 256 specs
def big(n,extra=0):
    ts='\n\n\n'.join(f'type T{i}\n    = T{i} Int' for i in range(n+extra))
    us='\n    , '.join(f'List.length (List.map (\\(T{i} k) -> k + n) (List.reverse [ T{i} n, T{i} {i} ]))' for i in range(n))
    return f'module Big exposing (big)\n\n\n{ts}\n\n\nbig : Int -> List Int\nbig n =\n    [ {us}\n    ]\n'
def bigc(n): return dict(Big=big(n),Z='module Z exposing (z)\n\n\nz : List Int -> Int\nz xs =\n    List.foldl (\\x a -> a + x * 2) 0 xs\n',A=main(['Big','Z'],'''
results : Int -> List String
results n =
    [ String.fromInt (Z.z (Big.big n)) ]
'''))
MB='''module B exposing (b)


type alias R =
    { note : Maybe String, n : Int }


mk : Int -> R
mk n =
    if n > 2 then
        { note = Just "x", n = n }

    else
        { note = Nothing, n = n }


b : Int -> String
b n =
    case (mk n).note of
        Just s ->
            s

        Nothing ->
            "-"
'''
MC='''module C exposing (c)


find : Int -> List ( Int, a ) -> Maybe a
find k xs =
    case xs of
        [] ->
            Nothing

        ( j, v ) :: rest ->
            if j == k then
                Just v

            else
                find k rest


c : Int -> String
c n =
    case find n [ ( 1, "a" ), ( 2, "b" ) ] of
        Just s ->
            s

        Nothing ->
            "?"
'''
MA=main(['B','C'],'''
results : Int -> List String
results n =
    [ B.b n, C.c n ]
''')
CASES['meet1']=dict(what='C.find gives its result through a closure taken out of a list; B uses Maybe String',mods=dict(A=MA,B=MB,C=MC),edit=[('C','find k xs =\n    case xs of','find k ys =\n    case [ \\() -> look k ys ] of\n        q :: _ ->\n            q ()\n\n        [] ->\n            Nothing\n\n\nlook : Int -> List ( Int, a ) -> Maybe a\nlook k xs =\n    case xs of')])
CASES['meet2']=dict(what='as meet1, C at Maybe Int only... (C.c uses ints)',mods=dict(A=MA,B=MB,C=MC.replace('"a"','1').replace('"b"','2').replace('            s\n','            String.fromInt s\n')),edit=CASES['meet1']['edit'])
HB='''module B exposing (b)

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE


d : BD.Decoder Int
d =
    BD.succeed () |> BD.andThen (\\_ -> BD.unsignedInt8)


b : Int -> String
b n =
    case BD.decode d (BE.encode (BE.unsignedInt8 n)) of
        Just k ->
            String.fromInt k

        Nothing ->
            "-"
'''
HC='''module C exposing (c)


type Box a
    = Box a
    | Hollow


hollow : Box a
hollow =
    Hollow


c : Int -> String
c n =
    case hollow of
        Hollow ->
            "h"

        Box _ ->
            "b"
'''
CASES['hollow']=dict(what='C.hollow = identity <| Hollow; B uses Bytes.Decode',mods=dict(A=MA,B=HB,C=HC),edit=[('C','hollow =\n    Hollow','hollow =\n    identity <|\n        Hollow')])

CASES['meet3']=dict(what='C.find itself runs its body through a closure taken out of a list (recursion inside the closure); B uses Maybe String',mods=dict(A=MA,B=MB,C=MC),edit=[('C','    case xs of\n        [] ->\n            Nothing\n\n        ( j, v ) :: rest ->\n            if j == k then\n                Just v\n\n            else\n                find k rest\n','    case\n        [ \\() ->\n            case xs of\n                [] ->\n                    Nothing\n\n                ( j, v ) :: rest ->\n                    if j == k then\n                        Just v\n\n                    else\n                        find k rest\n        ]\n    of\n        q :: _ ->\n            q ()\n\n        [] ->\n            Nothing\n')])

KB='''module B exposing (b)


type P
    = P Int (List Int)


mk : Int -> P
mk n =
    let
        a =
            n * n + 1
    in
    P a [ a ]


b : Int -> String
b n =
    let
        p =
            mk n

        (P x ys) =
            p
    in
    String.fromInt (x + List.length ys)
'''
KC='''module C exposing (c)


type Mode
    = On
    | Off


mode : Mode
mode =
    On


c : Int -> String
c n =
    case mode of
        On ->
            "on"

        Off ->
            "off"
'''
CASES['known']=dict(what='C.c has the program\'s only case on a constructor known at compile time; the edit removes it. B is unrelated',mods=dict(A=MA,B=KB,C=KC),edit=[('C','    case mode of\n        On ->\n            "on"\n\n        Off ->\n            "off"','    if n > 3 then\n        "on"\n\n    else\n        "off"')])
CASES['knownctl']=dict(what='control: C.c changes, but keeps the case',mods=dict(A=MA,B=KB,C=KC),edit=[('C','            "off"\n','            "of"\n')])
CASES['knownsep']=dict(what='the case is new, in a third module D that nobody but A knows',mods=dict(A=main(['B','D'],'''
results : Int -> List String
results n =
    [ B.b n, D.d n ]
'''),B=KB,D='module D exposing (d)\n\n\nd : Int -> String\nd n =\n    String.fromInt n\n'),edit=[('D','    String.fromInt n','    case Just n of\n        Just k ->\n            String.fromInt k\n\n        Nothing ->\n            ""')])
CASES['knownbytes']=dict(CASES['knownsep'],what='as knownsep, B is a Bytes decoder (BD.succeed () |> BD.andThen ..)',mods=dict(CASES['knownsep']['mods'],B=HB))
ALI=('B','f : Int -> Int\nf n','f : Int -> Int\nf =\n    fi\n\n\nfi : Int -> Int\nfi n')
LST2=dict(LST,A=LST['A'].replace('    [ B.f, C.f, D.f, E.f ]','    [ ( "b", B.f ), ( "c", C.f ), ( "d", D.f ), ( "e", E.f ) ]').replace('List (Int -> Int)','List ( String, Int -> Int )').replace('\\g ->','\\( _, g ) ->'))
CASES['listtup']=dict(what='list of tuples; B.f = fi',mods=LST2,edit=[ALI])
RC=dict(LST,A=LST['A'].replace('    [ B.f, C.f, D.f, E.f ]','    let\n        same : a -> a -> a\n        same x _ =\n            x\n    in\n    [ same B.f C.f, D.f ]'))
CASES['twoargs']=dict(what='B.f and C.f are two arguments of one type variable; order of the two swapped',mods=RC,edit=[('A','same B.f C.f','same C.f B.f')])
