import sys; sys.path.insert(0, '/tmp/rel')
from h import main
CASES = {}
# T: the type. Look: takes values apart. Pass: only holds and forwards (list, loop). Wrap: keeps one in a record of its own.
# Far: never imports T, uses values that Pass hands it. Eq: compares with ==.
PASS = '''module Pass exposing (drop, second)

import T


drop : Int -> List T.T -> List T.T
drop n xs =
    if n <= 0 then
        xs

    else
        case xs of
            [] ->
                []

            _ :: rest ->
                drop (n - 1) rest


second : Int -> T.T -> T.T -> T.T
second n a b =
    if n > 100 then
        second (n - 1) b a

    else
        b
'''
WRAP = '''module Wrap exposing (Box, make, open)

import T


type alias Box =
    { item : T.T, n : Int }


make : Int -> T.T -> Box
make n t =
    if n > 1000 then
        make (n - 1) t

    else
        { item = t, n = n }


open : Int -> Box -> T.T
open n b =
    if n > 1000 then
        open (n - 1) b

    else
        b.item
'''
FAR = '''module Far exposing (far)

import Pass


far n mk =
    if n > 1000 then
        far (n - 1) mk

    else
        Pass.drop 1 [ mk n, mk (n + 1), mk (n + 2) ]
'''
EQ = '''module Eq exposing (same)

import T


same : Int -> T.T -> T.T -> Bool
same n a b =
    if n > 1000 then
        same (n - 1) b a

    else
        a == b
'''
A = main(['Pass', 'Wrap', 'Far', 'Look', 'T', 'Eq'], '''
results : Int -> List String
results n =
    let
        t =
            Pass.second n (T.mk n) (T.mk (n + 1))

        u =
            Wrap.open n (Wrap.make n t)
    in
    String.fromInt (Look.look n u)
        :: (if Eq.same n t u then
                "same"

            else
                "differ"
           )
        :: List.map (\\x -> String.fromInt (Look.look n x)) (Far.far n T.mk)
''')
def case(name, what, t, look, edit, **kw):
    CASES[name] = dict(what=what, mods={'A': A, 'T': t, 'Look': look, 'Pass': PASS, 'Wrap': WRAP, 'Far': FAR, 'Eq': EQ}, edit=edit, **kw)
CU = '''module T exposing (T(..), mk)


type T
    = P Int String
    | Q String Int


mk : Int -> T
mk n =
    if n > 3 then
        P n "p"

    else
        Q "q" n
'''
LOOKU = '''module Look exposing (look)

import T


look : Int -> T.T -> Int
look n t =
    if n > 1000 then
        look (n - 1) t

    else
        case t of
            T.P a _ ->
                a

            _ ->
                n
'''
case('ctor-add', 'custom type gets a constructor R (never built)', CU, LOOKU, [('T', '    | Q String Int\n', '    | Q String Int\n    | R Int Int\n')])
case('ctor-add-front', 'custom type gets a constructor before the others (tags move)', CU, LOOKU, [('T', '    = P Int String\n    | Q', '    = O Int Int\n    | P Int String\n    | Q')])
case('ctor-rename', 'constructor Q is renamed QQ; nobody outside names Q', CU, LOOKU, [('T', '    | Q String Int', '    | QQ String Int'), ('T', '        Q "q" n', '        QQ "q" n')])
case('ctor-field', 'constructor P (used by Look) gets a third field', CU, LOOKU.replace('T.P a _', 'T.P a _'), [('T', 'P Int String', 'P Int String Int'), ('T', 'P n "p"', 'P n "p" n'), ('Look', 'T.P a _', 'T.P a _ _')])
case('ctor-field-type', 'a field of Q, which nobody outside names, changes from Int to String', CU, LOOKU, [('T', 'Q String Int', 'Q String String'), ('T', 'Q "q" n', 'Q "q" (String.fromInt n)')])
OP = CU.replace('T(..)', 'T, val').rstrip('\n') + '''


val : T -> Int
val t =
    case t of
        P a _ ->
            a

        Q _ b ->
            b + 1
'''
LOOKO = LOOKU.replace('''        case t of
            T.P a _ ->
                a

            _ ->
                n
''', '''        T.val t
''')
case('opaque-ctor-add', 'an OPAQUE type gets a constructor', OP, LOOKO, [('T', '    | Q String Int\n', '    | Q String Int\n    | R Int Int\n'), ('T', '            b + 1\n', '            b + 1\n\n        R a b ->\n            a + b\n')])
case('opaque-field-type', 'an OPAQUE type: a field of Q changes type', OP, LOOKO, [('T', 'Q String Int', 'Q String Float'), ('T', 'Q "q" n', 'Q "q" (toFloat n)'), ('T', 'b + 1', 'round b + 1')])
RE = '''module T exposing (T, mk)


type alias T =
    { a : Int, s : String }


mk : Int -> T
mk n =
    if n > 1000 then
        mk (n - 1)

    else
        { a = n, s = "s" }
'''
LOOKR = '''module Look exposing (look)

import T


look : Int -> T.T -> Int
look n t =
    if n > 1000 then
        look (n - 1) t

    else
        t.a
'''
case('rec-add', 'record alias gets a field', RE, LOOKR, [('T', '{ a : Int, s : String }', '{ a : Int, s : String, z : Int }'), ('T', 's = "s" }', 's = "s", z = n }')])
case('rec-field-type', 'the field s of the record alias, read by nobody, changes type', RE, LOOKR, [('T', 's : String', 's : Float'), ('T', 's = "s"', 's = 1.5')])
case('rec-rename', 'the field s of the record alias, read by nobody, is renamed', RE, LOOKR, [('T', 's : String', 's2 : String'), ('T', 's = "s"', 's2 = "s"')])
NT = '''module T exposing (T, mk, val)


type T
    = T Int


mk : Int -> T
mk n =
    if n > 1000 then
        mk (n - 1)

    else
        T n


val : T -> Int
val (T n) =
    n
'''
case('newtype-off', 'an opaque one-field wrapper gets a second field, so it may no longer be erased', NT, LOOKO, [('T', '    = T Int', '    = T Int Int'), ('T', '        T n\n', '        T n n\n'), ('T', 'val (T n)', 'val (T n _)')])
EN = '''module T exposing (T, mk, val)


type T
    = X
    | Y


mk : Int -> T
mk n =
    if n > 3 then
        X

    else
        Y


val : T -> Int
val t =
    case t of
        X ->
            1

        Y ->
            2
'''
case('enum-add', 'an opaque enum gets a value', EN, LOOKO, [('T', '    | Y\n', '    | Y\n    | Z\n'), ('T', '            2\n', '            2\n\n        Z ->\n            3\n')])
case('enum-to-data', 'an opaque enum gets a constructor with data', EN, LOOKO, [('T', '    | Y\n', '    | Y\n    | Z Int\n'), ('T', '            2\n', '            2\n\n        Z n ->\n            n\n')])
IN = '''module T exposing (T, mk, val)

import Inner


type T
    = P Inner.I Int
    | Q String Int


mk : Int -> T
mk n =
    if n > 3 then
        P (Inner.mk n) n

    else
        Q "q" n


val : T -> Int
val t =
    case t of
        P i a ->
            Inner.val i + a

        Q _ b ->
            b
'''
INNER = '''module Inner exposing (I, mk, val)


type I
    = J Int String
    | K String


mk : Int -> I
mk n =
    if n > 5 then
        J n "x"

    else
        K "k"


val : I -> Int
val i =
    case i of
        J n _ ->
            n

        K _ ->
            0
'''
case('inner-ctor-add', 'an opaque type INSIDE T gets a constructor; T is not edited', IN, LOOKO, [('Inner', '    | K String\n', '    | K String\n    | L Int Int\n'), ('Inner', '            0\n', '            0\n\n        L a b ->\n            a + b\n')])
CASES['inner-ctor-add']['mods']['Inner'] = INNER
case('inner-rec', 'a record alias INSIDE the custom type T gets a field; T is not edited', IN.replace('Inner.I Int', 'Inner.I Int'), LOOKO, [('Inner', '{ a : Int, s : String }', '{ a : Int, s : String, z : Int }'), ('Inner', 's = "s" }', 's = "s", z = n }')])
CASES['inner-rec']['mods']['Inner'] = '''module Inner exposing (I, mk, val)


type alias I =
    { a : Int, s : String }


mk : Int -> I
mk n =
    if n > 1000 then
        mk (n - 1)

    else
        { a = n, s = "s" }


val : I -> Int
val i =
    i.a
'''
