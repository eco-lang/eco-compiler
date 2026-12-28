import sys; sys.path.insert(0, '/tmp/rel')
from h import main
CASES = {}
SHAPE = '''module T exposing (Shape(..))


type Shape
    = Circle String
    | Square String
'''
MAKE = '''module Make exposing (many)

import T


many : Int -> List T.Shape -> List T.Shape
many n acc =
    if n <= 0 then
        acc

    else if n > 5 then
        many (n - 1) (T.Circle (String.fromInt n) :: acc)

    else
        many (n - 2) (T.Square (String.fromInt n) :: acc)
'''
TAKE = '''module Take exposing (total)

import T


total : List T.Shape -> Int -> Int
total xs acc =
    case xs of
        [] ->
            acc

        (T.Circle r) :: rest ->
            total rest (acc + String.length r)

        (T.Square a) :: rest ->
            total rest (acc - String.length a)
'''
PASS = '''module Pass exposing (drop, pick)

import T


drop : Int -> List T.Shape -> List T.Shape
drop n xs =
    if n <= 0 then
        xs

    else
        case xs of
            [] ->
                []

            _ :: rest ->
                drop (n - 1) rest


pick : Int -> T.Shape -> T.Shape -> T.Shape
pick n a b =
    if n > 0 then
        pick (n - 1) b a

    else
        a
'''
SMAIN = main(['T', 'Make', 'Take', 'Pass', 'Far'], '''
results : Int -> List String
results n =
    [ String.fromInt (Take.total (Pass.drop 1 (Make.many n [])) 0)
    , String.fromInt (Take.total [ Pass.pick n (T.Circle "abc") (T.Square "abcd") ] 0)
    , String.fromInt (Far.go n 0)
    ]
''')
FAR0 = '''module Far exposing (go)

import T


go : Int -> Int -> Int
go n acc =
    if n <= 0 then
        acc

    else
        go (n - 1) (acc + 1)
'''
FAR1 = '''go n acc =
    if n <= 0 then
        acc

    else
        case find n of
            Just (T.Circle r) ->
                go (n - 1) (acc + String.length r)

            _ ->
                go (n - 1) (acc + 1)


find : Int -> Maybe T.Shape
find n =
    if n > 1000 then
        find (n - 1000)

    else if n > 3 then
        Just (T.Circle "x")

    else
        Nothing
'''
OLD = FAR0[FAR0.index('go n acc'):]
CASES['maybe-untags'] = dict(what='Far, which imports only T, starts to use Maybe Shape. Make, Take and Pass are not edited.',
  mods={'A': SMAIN, 'T': SHAPE, 'Make': MAKE, 'Take': TAKE, 'Pass': PASS, 'Far': FAR0}, edit=[('Far', OLD, FAR1)])

# nullable: the outer Maybe Inner changes its null word when Inner gains a nullary constructor
PNULL = '''module N exposing (first)

import T


first : List T.Inner -> Int -> Maybe T.Inner
first xs n =
    case xs of
        [] ->
            Nothing

        x :: rest ->
            if n <= 0 then
                Just x

            else
                first rest (n - 1)
'''
CASES['port-unnulls'] = dict(what='A gets a port of type Maybe String. Look uses Maybe String and is not edited.', mods={
 'A': main(['Look'], '''
results : Int -> List String
results n =
    [ Look.name (Look.find n [ "a", "b" ]) n ]
'''),
 'Look': '''module Look exposing (find, name)


find : Int -> List String -> Maybe String
find n xs =
    case xs of
        [] ->
            Nothing

        x :: rest ->
            if n <= 0 then
                Just x

            else
                find (n - 1) rest


name : Maybe String -> Int -> String
name m n =
    if n > 100 then
        name m (n - 1)

    else
        case m of
            Just s ->
                s

            Nothing ->
                "none"
'''}, edit=[('A', 'port out : String -> Cmd msg', 'port out : String -> Cmd msg\n\n\nport save : Maybe String -> Cmd msg'), ('A', '( n, out (String.join "," (results n)) )', '( n, Cmd.batch [ out (String.join "," (results n)), save (Just "x") ] )')])

# erasure: Box is used at Box Int everywhere; another module declares a recursive type through it
BOX = '''module Box exposing (Box(..))


type Box a
    = Box a
'''
BMAKE = '''module Make exposing (up)

import Box


up : Int -> Box.Box %s -> Box.Box %s
up n b =
    if n <= 0 then
        b

    else
        case b of
            Box.Box x ->
                up (n - 1) (Box.Box (%s))
'''
BPASS = '''module Pass exposing (pick)

import Box


pick : Int -> Box.Box %s -> Box.Box %s -> Box.Box %s
pick n a b =
    if n > 0 then
        pick (n - 1) b a

    else
        a
'''
ROSE0 = '''module Rose exposing (size)

import Box


size : Int -> Int -> Int
size n acc =
    if n <= 0 then
        acc

    else
        size (n - 1) (acc + 2)
'''
ROSE1 = '''type R
    = R Int (Box.Box R)
    | End


size : Int -> Int -> Int
size n acc =
    walk (build n) acc


build : Int -> R
build n =
    if n <= 0 then
        End

    else
        R n (Box.Box (build (n - 1)))


walk : R -> Int -> Int
walk r acc =
    case r of
        End ->
            acc

        R n (Box.Box rest) ->
            walk rest (acc + n)
'''
ROLD = ROSE0[ROSE0.index('size : Int'):]
ROSE2 = '''type T
    = T (Box.Box T)
    

size : Int -> Int -> Int
size n acc =
    case spin n of
        T _ ->
            acc


spin : Int -> T
spin n =
    if n < 0 then
        spin (n + 1)

    else
        T (Box.Box (spin (n - 1)))
'''
for nm, ty, ex, lit, out in (('int', 'Int', 'x + n', '3', 'String.fromInt x'), ('str', 'String', 'x ++ "a"', '"q"', 'x')):
    A = main(['Box exposing (Box(..))', 'Make', 'Pass', 'Rose'], f'''
results : Int -> List String
results n =
    [ case Make.up n (Pass.pick n (Box {lit}) (Box {lit})) of
        Box x ->
            {out}
    , String.fromInt (Rose.size n 0)
    ]
''')
    M = {'A': A, 'Box': BOX, 'Make': BMAKE % (ty, ty, ex), 'Pass': BPASS % (ty, ty, ty), 'Rose': ROSE0}
    CASES['rec-data-' + nm] = dict(what=f'Rose declares and uses type R = R Int (Box R) | End. Make/Pass use Box {ty} and are not edited.', mods=M, edit=[('Rose', ROLD, ROSE1)])
    CASES['rec-unerases-' + nm] = dict(what=f'Rose declares and uses type T = T (Box T). Make/Pass use Box {ty} and are not edited.', mods=M, edit=[('Rose', ROLD, ROSE2)])

# control for the program-wide "was anything erased" switch
import copy
c = copy.deepcopy(CASES['rec-unerases-str']); c['what'] = 'as rec-unerases-str, but another wrapper (Keep) stays erased'
c['mods']['Keep'] = '''module Keep exposing (Keep(..), k)


type Keep
    = Keep String


k : Int -> Keep -> Keep
k n x =
    if n > 0 then
        k (n - 1) x

    else
        x
'''
c['mods']['A'] = c['mods']['A'].replace('import Rose', 'import Rose\nimport Keep').replace('    , String.fromInt (Rose.size n 0)', '''    , String.fromInt (Rose.size n 0)
    , case Keep.k n (Keep.Keep "z") of
        Keep.Keep s ->
            s''')
CASES['unerase-ctl'] = c
# first erased wrapper of a program: a second constructor is dropped nowhere near Other
CASES['first-erased'] = dict(what='Q.W, a type nobody else mentions, loses its second constructor, so it is the first wrapper of the program to be erased. Other is not edited and does not import Q.', mods={
 'A': main(['Q', 'Other'], '''
results : Int -> List String
results n =
    [ Q.run n, Other.show n (Other.make n) ]
'''),
 'Q': '''module Q exposing (run)


type W
    = W String
    | V


run : Int -> String
run n =
    case go n (W "a") of
        W s ->
            s

        _ ->
            ""


go : Int -> W -> W
go n w =
    if n > 0 then
        go (n - 1) w

    else
        w
''',
 'Other': '''module Other exposing (make, show)


type P
    = P Int Int
    | Z


make : Int -> P
make n =
    if n > 10 then
        make (n - 1)

    else if n > 3 then
        P n n

    else
        Z


show : Int -> P -> String
show n p =
    if n > 0 then
        show (n - 1) p

    else
        case p of
            P a b ->
                String.fromInt (a + b)

            Z ->
                "z"
'''}, edit=[('Q', '    = W String\n    | V', '    = W String'), ('Q', '\n        _ ->\n            ""\n', '')])

# nested nullability: Inner gains a nullary constructor
CASES['null-word'] = dict(what='T.Inner gains a nullary constructor. N only makes and Use only matches Maybe Inner; Hold keeps a Maybe Inner.', mods={
 'A': main(['T', 'N', 'Use', 'Hold'], '''
results : Int -> List String
results n =
    [ Use.name n (Hold.pick n (N.first (T.some n) n) (N.first [] n)) ]
'''),
 'T': '''module T exposing (Inner, some, text)


type Inner
    = One String
    | Two String String


some : Int -> List Inner
some n =
    if n > 100 then
        some (n - 1)

    else
        [ One "a", Two "b" "c", One "d" ]


text : Inner -> Int -> String
text i n =
    if n > 100 then
        text i (n - 1)

    else
        case i of
            One s ->
                s

            Two s _ ->
                s
''', 'N': PNULL,
 'Hold': '''module Hold exposing (pick)

import T


pick : Int -> Maybe T.Inner -> Maybe T.Inner -> Maybe T.Inner
pick n a b =
    if n > 100 then
        pick (n - 1) b a

    else
        a
''',
 'Use': '''module Use exposing (name)

import T


name : Int -> Maybe T.Inner -> String
name n m =
    if n > 100 then
        name (n - 1) m

    else
        case m of
            Just i ->
                T.text i n

            Nothing ->
                "none"
'''}, edit=[('T', '    | Two String String', '    | Two String String\n    | Zero'), ('T', '            Two s _ ->\n                s', '            Two s _ ->\n                s\n\n            Zero ->\n                "0"')])

# which member of a cycle of nullable types is dropped
CYC = '''module Cyc exposing (AA(..), BB(..), build, depth)


type AA
    = NA
    | CA BB


type BB
    = NB
    | CB AA


build : Int -> AA
build n =
    if n <= 0 then
        NA

    else
        CA (CB (build (n - 1)))


depth : AA -> Int -> Int
depth a acc =
    case a of
        NA ->
            acc

        CA NB ->
            acc

        CA (CB r) ->
            depth r (acc + 1)
'''
CASES['cycle-elect'] = dict(what='Aaa, which imports Cyc, starts to use type Opt = None | Some BB (key sorts before those of Cyc). Cyc is not edited.', mods={
 'A': main(['Cyc', 'Aaa'], '''
results : Int -> List String
results n =
    [ String.fromInt (Cyc.depth (Cyc.build n) 0), String.fromInt (Aaa.go n 0) ]
'''), 'Cyc': CYC, 'Aaa': '''module Aaa exposing (go)

import Cyc


go : Int -> Int -> Int
go n acc =
    if n <= 0 then
        acc

    else
        go (n - 1) (acc + 2)
'''}, edit=[('Aaa', '''go : Int -> Int -> Int
go n acc =
    if n <= 0 then
        acc

    else
        go (n - 1) (acc + 2)
''', '''type Opt
    = None
    | Some Cyc.BB


go : Int -> Int -> Int
go n acc =
    if n <= 0 then
        acc

    else
        case mk n of
            None ->
                go (n - 1) (acc + 2)

            Some _ ->
                go (n - 1) (acc + 3)


mk : Int -> Opt
mk n =
    if n > 100 then
        mk (n - 1)

    else if n > 2 then
        Some (Cyc.CB Cyc.NA)

    else
        None
''')])

# erased wrapper of a function type: a `_caf` appears / disappears
CASES['fn-wrapper'] = dict(what='Rose starts to declare and use type T = T (Fn T). Defs holds `inc : Fn Int` as a top-level value; User calls it through Fn.', mods={
 'A': main(['Fn', 'Defs', 'User', 'Rose'], '''
results : Int -> List String
results n =
    [ String.fromInt (User.run n Defs.inc 1), String.fromInt (Rose.size n 0) ]
'''),
 'Fn': '''module Fn exposing (Fn(..))


type Fn a
    = Fn (Int -> a)
''',
 'Defs': '''module Defs exposing (inc)

import Fn


inc : Fn.Fn Int
inc =
    Fn.Fn (\\x -> x * 3 + 1)
''',
 'User': '''module User exposing (run)

import Fn


run : Int -> Fn.Fn Int -> Int -> Int
run n f acc =
    if n <= 0 then
        acc

    else
        case f of
            Fn.Fn g ->
                run (n - 1) f (g acc)
''', 'Rose': ROSE0.replace('import Box', 'import Fn')}, edit=[('Rose', ROLD, '''type T
    = T (Fn.Fn T)


size : Int -> Int -> Int
size n acc =
    case spin n of
        T _ ->
            acc


spin : Int -> T
spin n =
    if n < 0 then
        spin (n + 1)

    else
        T (Fn.Fn (\\k -> spin k))
''')])

c = copy.deepcopy(CASES['null-word']); c['what'] = 'T.Inner = One String String | Zero becomes One String | Zero and so nullable itself. N, Use and Hold (Maybe Inner) are not edited.'
c['mods']['T'] = '''module T exposing (Inner, some, text)


type Inner
    = One Pay
    | Zero


type alias Pay =
    Int


some : Int -> List Inner
some n =
    if n > 100 then
        some (n - 1)

    else
        [ One (conv n), Zero, One (conv 3) ]


conv : Int -> Pay
conv n =
    if n > 100 then
        conv (n - 1)

    else
        n


text : Inner -> Int -> String
text i n =
    if n > 100 then
        text i (n - 1)

    else
        case i of
            One s ->
                Debug.toString s

            Zero ->
                "0"
'''
c['mods']['T'] = c['mods']['T'].replace('Debug.toString s', '"one"')
c['edit'] = [('T', '    Int\n', '    String\n'), ('T', '    else\n        n\n', '    else\n        String.fromInt n\n')]
CASES['null-word2'] = c

c = copy.deepcopy(CASES['cycle-elect']); c['what'] = 'control: the same edit, but in a module whose name sorts after Cyc'
c['mods']['Zaa'] = c['mods'].pop('Aaa').replace('module Aaa', 'module Zaa'); c['mods']['A'] = c['mods']['A'].replace('Aaa', 'Zaa'); c['edit'] = [('Zaa', o, n) for _, o, n in c['edit']]
CASES['cycle-ctl'] = c

# inline chain of 8 modules
ch = {'A': main(['U'], '''
results : Int -> List String
results n =
    [ String.fromInt (U.go n 0) ]
'''), 'U': '''module U exposing (go)

import C1


go : Int -> Int -> Int
go n acc =
    if n <= 0 then
        acc

    else
        go (n - 1) (C1.f acc)
'''}
for i in range(1, 9):
    ch[f'C{i}'] = f'module C{i} exposing (f)\n\n' + (f'import C{i+1}\n\n\nf : Int -> Int\nf x =\n    C{i+1}.f (x + {i})\n' if i < 8 else '\nf : Int -> Int\nf x =\n    x * 7\n')
CASES['chain'] = dict(what='C8.f (x * 7) becomes x * 9. U calls C1.f which calls C2.f ... C8.f, eight modules deep.', mods=ch, edit=[('C8', 'x * 7', 'x * 9')])
big = 'x * 7'
CASES['chain-thresh'] = dict(what='C8.f grows past the size at which it is copied.', mods=ch, edit=[('C8', '    x * 7', '    if x > 3 then\n        x * 7 + x * x + 3 * x - 1\n\n    else if x < 100 then\n        x * 5 + 2 - x * x * x\n\n    else\n        x * 11 + 4')])

# which closure a singleton site is stamped with
REP = {
 'A': main(['Lib', 'Mid', 'Aaa', 'Zed'], '''
results : Int -> List String
results n =
    [ String.fromInt (Mid.run (Zed.fun n) n 0), String.fromInt (Aaa.go n) ]
'''),
 'Lib': '''module Lib exposing (adder)


adder : Int -> (Int -> Int)
adder k =
    \\x -> x * 3 + k
''',
 'Mid': '''module Mid exposing (run)


run : (Int -> Int) -> Int -> Int -> Int
run f n acc =
    if n <= 0 then
        acc

    else
        run f (n - 1) (f acc)
''',
 'Zed': '''module Zed exposing (fun)

import Lib


fun : Int -> (Int -> Int)
fun n =
    if n > 100 then
        fun (n - 1)

    else
        Lib.adder (n + 1)
''',
 'Aaa': '''module Aaa exposing (go)


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        n
'''}
CASES['rep'] = dict(what='Aaa starts to copy Lib.adder too, so the same source lambda has a second copy with a smaller symbol. Mid.run is not edited; nor is Zed.', mods=REP, edit=[
 ('Aaa', 'exposing (go)\n', 'exposing (go)\n\nimport Lib\n'), ('Aaa', '    else\n        n\n', '    else\n        apply (Lib.adder n) n\n\n\napply : (Int -> Int) -> Int -> Int\napply f n =\n    if n > 100 then\n        apply f (n - 1)\n\n    else\n        f n\n')])
c = copy.deepcopy(CASES['rep']); c['what'] = 'control: the copy is made in a module whose name sorts last'
c['mods']['Zzz'] = c['mods'].pop('Aaa').replace('module Aaa', 'module Zzz'); c['mods']['A'] = c['mods']['A'].replace('Aaa', 'Zzz'); c['edit'] = [('Zzz', o, n) for _, o, n in c['edit']]
CASES['rep-ctl'] = c

# a second instance of a function passed as a value
CASES['second-inst'] = dict(what='Oth starts to use Lib.pair at String. Mid.run gets Lib.pair at Int, passed as a value, and is not edited.', mods={
 'A': main(['Lib', 'Mid', 'Oth'], '''
results : Int -> List String
results n =
    [ String.fromInt (List.length (Mid.run Lib.pair n [])), Oth.go n ]
'''),
 'Lib': '''module Lib exposing (pair)


pair : a -> Int -> List a -> List a
pair a n xs =
    if n <= 0 then
        a :: xs

    else
        pair a (n - 2) (a :: xs)
''',
 'Mid': '''module Mid exposing (run)


run : (Int -> Int -> List Int -> List Int) -> Int -> List Int -> List Int
run f n acc =
    if n <= 0 then
        acc

    else
        run f (n - 1) (f n 1 acc)
''',
 'Oth': '''module Oth exposing (go)

import Lib


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        "x"
'''}, edit=[('Oth', '        "x"', '        String.concat (Lib.pair "x" n [])')])

# a caller that makes a function's last out-of-line use disappear / a function inlined away
CASES['last-use'] = dict(what='A stops passing B.small as a value; it is then only called, copied everywhere, and pruned.', mods={
 'A': main(['B', 'D'], '''
results : Int -> List String
results n =
    List.map (B.small n) [ "a" ] ++ [ D.d n "k" ]
'''),
 'B': '''module B exposing (small)


small : Int -> String -> String
small n s =
    s ++ String.fromInt n
''',
 'D': '''module D exposing (d)

import B


d : Int -> String -> String
d n s =
    if n <= 0 then
        s

    else
        d (n - 1) (B.small n s)
'''}, edit=[('A', 'List.map (B.small n) [ "a" ]', '[ B.small n "a" ]')])

for a, b in (('rep', 'rep2'), ('rep-ctl', 'rep2-ctl')):
    c = copy.deepcopy(CASES[a]); c['what'] += ' (Lib.adder returns a closure that is not merged into its own parameters)'
    c['mods']['Lib'] = c['mods']['Lib'].replace('    \\x -> x * 3 + k\n', '    let\n        q =\n            k * k\n    in\n    \\x -> x * 3 + q\n'); CASES[b] = c

for nm, other in (('rep3', 'Aaa'), ('rep3-ctl', 'Zzz')):
    CASES[nm] = dict(what=f'{other} starts to use Lib.adder too. Mid.run is not edited; nor is Bas, which makes the closure for it.', mods={
 'A': main(['Bas', 'Mid', other], f'''
results : Int -> List String
results n =
    [ String.fromInt (Bas.go n), String.fromInt ({other}.go n) ]
'''), 'Lib': '''module Lib exposing (adder)


adder : Int -> (Int -> Int)
adder k =
    let
        q =
            k * k
    in
    \\x -> x * 3 + q
''', 'Mid': REP['Mid'], 'Bas': '''module Bas exposing (go)

import Lib
import Mid


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        Mid.run (Lib.adder n) n 0
''', other: REP['Aaa'].replace('Aaa', other)}, edit=[
 (other, 'exposing (go)\n', 'exposing (go)\n\nimport Lib\nimport Mid\n'), (other, '    else\n        n\n', '    else\n        Mid.run (Lib.adder n) 3 n\n')])

OTH = '''module %s exposing (go)


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        n
'''
for nm, other in (('rep4', 'Aaa'), ('rep4-ctl', 'Zzz')):
    CASES[nm] = dict(what=f'{other} starts to call Lib.tw, which is copied into its callers with the closure it makes. Mid.run is not edited; nor is Bas, the other caller.', mods={
 'A': main(['Bas', other], f'''
results : Int -> List String
results n =
    [ String.fromInt (Bas.go n), String.fromInt ({other}.go n) ]
'''), 'Lib': '''module Lib exposing (tw)

import Mid


tw : Int -> Int -> Int
tw k a =
    Mid.run (\\x -> x * 3 + k) a 0
''', 'Mid': REP['Mid'], 'Bas': (OTH % 'Bas').replace('(go)\n', '(go)\n\nimport Lib\n').replace('else\n        n\n', 'else\n        Lib.tw n 4\n'), other: OTH % other}, edit=[
 (other, 'exposing (go)\n', 'exposing (go)\n\nimport Lib\n'), (other, '    else\n        n\n', '    else\n        Lib.tw n 5\n')])
# a second copy whose captured variable has another type: Lib.tw is polymorphic in what it captures
c = copy.deepcopy(CASES['rep4-ctl']); c['what'] = 'Zzz calls Lib.tw at another type, so its copy of the closure captures a String where the copy in Bas captures an Int. Mid.run is not edited; nor is Bas.'
c['mods']['Lib'] = '''module Lib exposing (tw)

import Mid


tw : a -> Int -> Int
tw k a =
    Mid.run (\\x -> x * 3 + List.length [ k ]) a 0
'''
c['edit'] = [c['edit'][0], ('Zzz', '    else\n        n\n', '    else\n        Lib.tw "s" n\n')]
CASES['rep5'] = c

NT = '''module Mid exposing (run)


run : (Int -> Int) -> Int -> Int -> Int
run f n acc =
    if n <= 0 then
        acc

    else
        f n + run f (n - 1) (acc + run f (n - 3) 1)
'''
for a, b in (('rep4', 'rep6'), ('rep4-ctl', 'rep6-ctl'), ('rep5', 'rep7')):
    c = copy.deepcopy(CASES[a]); c['mods']['Mid'] = NT; CASES[b] = c
c = copy.deepcopy(CASES['rep7']); c['what'] = c['what'].replace('Zzz', 'Aaa')
c['mods']['Aaa'] = c['mods'].pop('Zzz').replace('module Zzz', 'module Aaa'); c['mods']['A'] = c['mods']['A'].replace('Zzz', 'Aaa'); c['edit'] = [('Aaa', o, n) for _, o, n in c['edit']]
CASES['rep7b'] = c

HOF = '''module Hof exposing (app)


app : (Int -> Int) -> Int -> Int
app f n =
    if n <= 0 then
        0

    else
        f n + app f (n - 1) * app f (n - 3)
'''
USE = '''module %s exposing (go)

import Hof


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        Hof.app (\\x -> x * %s) n
'''
def hof(names, new, what):
    ms = {'A': main(names + [new], 'results : Int -> List String\nresults n =\n    [ ' + '\n    , '.join(f'String.fromInt ({q}.go n)' for q in names + [new]) + '\n    ]'), 'Hof': HOF, new: OTH % new}
    for i, q in enumerate(names): ms[q] = USE % (q, 3 + i)
    return dict(what=what, mods=ms, edit=[(new, 'exposing (go)\n', 'exposing (go)\n\nimport Hof\n'), (new, '    else\n        n\n', '    else\n        Hof.app (\\x -> x - 8) n\n')])
CASES['hof2'] = hof(['Mmm'], 'Zzz', 'Zzz starts to call Hof.app with a function of its own. Mmm, the only other caller, is not edited.')
CASES['hof2a'] = hof(['Mmm'], 'Aaa', 'the same, in a module that sorts first')
CASES['hof3'] = hof(['Mmm', 'Nnn'], 'Aaa', 'a third caller of Hof.app with a function of its own')

# matchSpec: a value whose type at the call site is not the exact type of a spec
CASES['papres'] = dict(what='Oth starts to use Lib.step with another first function, so a second spec of Lib.step has the same layout. Mid.run gets Lib.step partially applied and is not edited.', mods={
 'A': main(['Bas', 'Oth'], '''
results : Int -> List String
results n =
    [ String.fromInt (Bas.go n), String.fromInt (Oth.go n) ]
'''),
 'Lib': '''module Lib exposing (step)


step : (Int -> Int) -> Int -> Int -> Int
step f k n =
    if n <= 0 then
        k

    else
        f n + step f k (n - 1) * step f k (n - 3)
''', 'Mid': NT.replace('f n + run f (n - 1) (acc + run f (n - 3) 1)', 'f n + run f (n - 1) (acc + run f (n - 3) 1)'),
 'Bas': '''module Bas exposing (go)

import Lib
import Mid


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        Mid.run (Lib.step (\\x -> x + 2) n) n 0
''', 'Oth': OTH % 'Oth'}, edit=[('Oth', 'exposing (go)\n', 'exposing (go)\n\nimport Lib\n'), ('Oth', '    else\n        n\n', '    else\n        Lib.step (\\x -> x * 9) 2 n\n')])
# member arity: the global's specs disagree

import importlib.util as _iu
_s = _iu.spec_from_file_location('rs', '/tmp/ic/review-sound/cases_def.py'); _m = _iu.module_from_spec(_s); _s.loader.exec_module(_m)
for q in ('forwarder', 'hoist', 'mark2', 'debug', 'ctor', 'alias', 'eta'):
    if q in _m.CASES: CASES['rs-' + q] = _m.CASES[q]

# member arity: one closure more with the same member set, of another number of parameters at once
CASES['arity-set'] = dict(what='Oth starts to pass a function that takes its two arguments one at a time (returns a closure from a let) to Mid.run2. Mid.run2 is not edited; Bas passes a two-argument lambda.', mods={
 'A': main(['Bas', 'Oth'], '''
results : Int -> List String
results n =
    [ String.fromInt (Bas.go n), String.fromInt (Oth.go n) ]
'''),
 'Mid': '''module Mid exposing (Op, run)


type alias Op =
    { f : Int -> Int -> Int }


run : List Op -> Int -> Int
run ops n =
    case ops of
        [] ->
            n

        o :: rest ->
            o.f n (run rest n) + run rest (n - 1)
''', 'Bas': '''module Bas exposing (go)

import Mid


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        Mid.run [ { f = \\a b -> a * 2 + b }, { f = \\a b -> a - b } ] n
''', 'Oth': OTH % 'Oth'}, edit=[('Oth', 'exposing (go)\n', 'exposing (go)\n\nimport Mid\n'), ('Oth', '    else\n        n\n', '''    else
        Mid.run [ { f = curried n } ] n


curried : Int -> Int -> (Int -> Int)
curried k a =
    if k > 3 then
        \\b -> a + b

    else
        let
            c =
                a * k
        in
        \\b -> c - b
''')])
# hoist: same constants with closed types in two modules (shared), and the last user goes away
CASES['hoist-share'] = dict(what='Aaa starts to hold the same constant list as Zed, at a closed type.', mods={
 'A': main(['Aaa', 'Zed'], '''
results : Int -> List String
results n =
    [ String.fromInt (Zed.z n), String.fromInt (Aaa.a n) ]
'''), 'Zed': '''module Zed exposing (z)


z : Int -> Int
z n =
    if n <= 0 then
        0

    else
        List.length [ ( n, [] ), ( 2, [ "a" ] ) ] + List.sum [ 4, 5, 6 ] + z (n - 1)
''', 'Aaa': '''module Aaa exposing (a)


a : Int -> Int
a n =
    if n <= 0 then
        0

    else
        List.sum [ 4, 5 ] + a (n - 1)
'''}, edit=[('Aaa', '[ 4, 5 ]', '[ 4, 5, 6 ]')])
for q in ('hof2', 'maybe-untags', 'chain', 'papres', 'port-unnulls', 'first-erased', 'rs-forwarder', 'rs-hoist'):
    c = copy.deepcopy(CASES[q]); c['flags'] = []; CASES['dev-' + q] = c

for a, b in (('rep6', 'rep8'), ('rep6-ctl', 'rep8-ctl')):
    c = copy.deepcopy(CASES[a]); c['mods']['Lib'] = '''module Lib exposing (tw)

import Mid


tw : Int -> Int -> Int
tw k a =
    Mid.run (\\x -> k) a 0
'''
    CASES[b] = c
# the wrapped function is not itself a closure: a `_caf` spec comes and goes with the erasure
c = copy.deepcopy(CASES['fn-wrapper']); c['what'] += ' Here inc is computed, not a lambda.'
c['mods']['Defs'] = '''module Defs exposing (inc)

import Fn


inc : Fn.Fn Int
inc =
    pick 3


pick : Int -> Fn.Fn Int
pick n =
    if n > 10 then
        pick (n - 1)

    else if n > 2 then
        Fn.Fn (\\x -> x * n + 1)

    else
        Fn.Fn (\\x -> x - n)
'''
CASES['fn-wrapper2'] = c
for a in ('rep6', 'rep6-ctl', 'rep7', 'rep7b'):
    c = copy.deepcopy(CASES[a]); c['config'] = {'inline': {'postMonoThreshold': 25}}; CASES[a + 'i'] = c
