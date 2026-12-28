MAIN = '''port module A exposing (main)

%s
import Platform


port out : String -> Cmd msg


%s


main : Program Int Int ()
main =
    Platform.worker
        { init = \\n -> ( n, out (String.join "," (results n)) )
        , update = \\_ m -> ( m, Cmd.none )
        , subscriptions = \\_ -> Sub.none
        }
'''
def main(imports, body): return MAIN % ('\n'.join('import ' + i for i in imports), body.strip('\n'))
CASES = {}
CASES['alias'] = dict(what='B.f only names C.g1; the edit makes it name C.g2. A calls B.f.', mods={
 'A': main(['B'], '''
results : Int -> List String
results n =
    [ String.fromInt (B.f n 7) ]
'''),
 'B': '''module B exposing (f)

import C


f : Int -> Int -> Int
f =
    C.g1
''',
 'C': '''module C exposing (g1, g2)


g1 : Int -> Int -> Int
g1 a b =
    if a <= 0 then
        b

    else
        g1 (a - 1) (b + a)


g2 : Int -> Int -> Int
g2 a b =
    if a <= 0 then
        b

    else
        g2 (a - 1) (b * a)
'''}, edit=[('B', '    C.g1', '    C.g2')])
CASES['eta'] = dict(what='the body of C.mk grows past the eta threshold; B.g calls C.mk and is not edited.', mods={
 'A': main(['B'], '''
results : Int -> List String
results n =
    List.map (\\h -> String.fromInt (h n)) [ B.g n, B.g 5 ]
'''),
 'B': '''module B exposing (g)

import C


g : Int -> C.St
g x =
    C.mk x x
''',
 'C': '''module C exposing (St, mk)


type alias St =
    Int -> Int


big : Int -> Int -> St
big a b =
    if a <= 0 then
        \\s -> s + b

    else if a == 77 then
        \\s -> s * b

    else
        big (a - 1) (b + a * 3)


mk : Int -> Int -> St
mk a b =
    big a b
'''}, edit=[('C', '    big a b\n', '    big (a + b * 2 + a * a + b * b) (b + 1 + a * 3 + a * b * 7)\n')])
CASES['sig'] = dict(what='the lambda-set signature of C.pick changes; B.wrap passes it on; A calls B.wrap. Only C is edited.', mods={
 'A': main(['B'], '''
run : Maybe (Int -> Int) -> Int -> Int
run m n =
    case m of
        Just f ->
            if n > 100 then
                run m (n - 1)

            else
                f n

        Nothing ->
            0


results : Int -> List String
results n =
    [ String.fromInt (run (B.wrap (\\x -> x + n) (\\x -> x * n) (List.range 1 n)) n) ]
'''),
 'B': '''module B exposing (wrap)

import C


wrap : (Int -> Int) -> (Int -> Int) -> List Int -> Maybe (Int -> Int)
wrap f g items =
    case items of
        [] ->
            Nothing

        _ :: rest ->
            if List.length rest > 1000 then
                wrap f g rest

            else
                C.pick f g rest
''',
 'C': '''module C exposing (pick)


pick : (Int -> Int) -> (Int -> Int) -> List Int -> Maybe (Int -> Int)
pick f g items =
    case items of
        [] ->
            Just f

        x :: rest ->
            if x > 1000 then
                Just f

            else
                pick f g rest
'''}, edit=[('C', '''        [] ->
            Just f
''', '''        [] ->
            Just g
''')])
CASES['forwarder'] = dict(what='the body of AaUp.up becomes a bare call of Char.toUpper, so it is a second forwarder of that kernel function, with a smaller symbol. Mid.conv is not edited and does not name AaUp.', mods={
 'A': main(['AaUp', 'Mid'], '''
results : Int -> List String
results n =
    [ Mid.conv Char.toUpper n "abc"
    , String.fromList (List.map AaUp.up [ 'x', 'y' ])
    ]
'''),
 'Mid': '''module Mid exposing (conv)


conv : (Char -> Char) -> Int -> String -> String
conv f n s =
    if n <= 0 then
        s

    else
        conv f (n - 1) (String.map f s)
''',
 'AaUp': '''module AaUp exposing (up)


up : Char -> Char
up c =
    if c == 'q' then
        c

    else
        Char.toUpper c
'''}, edit=[('AaUp', '''    if c == 'q' then
        c

    else
        Char.toUpper c''', '    Char.toUpper c')])
CASES['mark2'] = dict(what='A stops using B.bump partially applied and calls it with all arguments. B.bump is still referred to before inlining, and by nothing after it.', mods={
 'A': main(['B'], '''
results : Int -> List String
results n =
    List.map String.fromInt (List.map (B.bump n) (List.range 1 n)) ++ [ String.fromInt (B.other n 0) ]
'''),
 'B': '''module B exposing (bump, other)


bump : Int -> Int -> Int
bump a b =
    a * 3 + b


other : Int -> Int -> Int
other a acc =
    if a <= 0 then
        acc

    else
        other (a - 2) (acc + a)
'''}, edit=[('A', '(B.bump n)', '(\\y -> B.bump n y)')])
CASES['hoist'] = dict(what='Aaa gets a function with the same constant data as Zed, at a type with an open variable. Zed is not edited.', mods={
 'A': main(['Aaa', 'Zed'], '''
results : Int -> List String
results n =
    [ String.fromInt (Zed.z n), String.fromInt (Aaa.a n) ]
'''),
 'Zed': '''module Zed exposing (z)


len : List a -> Int -> Int
len xs acc =
    case xs of
        [] ->
            acc

        _ :: rest ->
            len rest (acc + 1)


z : Int -> Int
z n =
    if n <= 0 then
        0

    else
        len [ ( 1, [] ), ( 2, [] ), ( 3, [] ) ] n + z (n - 1)
''',
 'Aaa': '''module Aaa exposing (a)


len : List a -> Int -> Int
len xs acc =
    case xs of
        [] ->
            acc

        _ :: rest ->
            len rest (acc + 1)


a : Int -> Int
a n =
    if n <= 0 then
        0

    else
        len [ ( 1, [] ), ( 2, [] ) ] n + a (n - 1)
'''}, edit=[('Aaa', '[ ( 1, [] ), ( 2, [] ) ]', '[ ( 1, [] ), ( 2, [] ), ( 3, [] ) ]')])
CASES['ctor'] = dict(what='B.mk was the constructor C.Box and becomes a function. Mid.total is not edited and does not name B.mk.', mods={
 'A': main(['B', 'Mid'], '''
results : Int -> List String
results n =
    [ String.fromInt (Mid.total B.mk (List.range 1 n) 0) ]
'''),
 'B': '''module B exposing (mk)

import C


mk : Int -> C.Box
mk =
    C.Box
''',
 'C': '''module C exposing (Box(..), get)


type Box
    = Box Int


get : Box -> Int
get (Box n) =
    n
''',
 'Mid': '''module Mid exposing (total)

import C


total : (Int -> C.Box) -> List Int -> Int -> Int
total f items acc =
    case items of
        [] ->
            acc

        x :: rest ->
            total f rest (acc + C.get (f x))
'''}, edit=[('B', 'mk =\n    C.Box', 'mk n =\n    C.Box (n + 1)')])
CASES['debug'] = dict(what='a function that nothing uses gets a Debug.log.', mods={
 'A': main(['B'], '''
results : Int -> List String
results n =
    [ String.fromInt (B.used n) ]
'''),
 'B': '''module B exposing (used)


used : Int -> Int
used n =
    n + 1


unused : Int -> Int
unused n =
    n + 2
'''}, edit=[('B', '    n + 2', '    Debug.log "x" n + 2')])
