import sys
sys.path.insert(0, '/tmp/rel'); sys.path.insert(0, '/tmp/rel/front')
from h import main
import cases as K
CASES = {}
C = CASES
chain = K.chain
R = 'results n =\n'
def small(what, mods, edit, **kw): return dict(what=what, mods=mods, edit=edit, **kw)

# is the c1 fan-out of 'hiddenctor' due to losing the erased wrapper?
C['wrap2'] = chain('control: the private type has two constructors already and gets a third', [('Core', '    = Hidden Int\n', '    = Hidden Int\n    | Hid2 Int\n    | Hid3\n')])
C['aliasname'] = chain('the PRIVATE part of an annotation: an exported signature names Model by its expansion instead', [('Core', 'touch : Model -> Model', 'touch : { count : Int, label : String } -> Model')])
C['privalias'] = small('a private record alias in an exposed signature gets another NAME; same fields', {
 'A': main(['Core', 'Mid'], '''
results : Int -> List String
results n =
    [ String.fromInt (Mid.go (Core.mk n)) ]
'''),
 'Mid': 'module Mid exposing (go)\n\nimport Core\n\n\ngo m =\n    Core.get (Core.up m)\n',
 'Core': 'module Core exposing (get, mk, up)\n\n\ntype alias Priv =\n    { x : Int }\n\n\nmk : Int -> Priv\nmk n =\n    { x = n }\n\n\nup : Priv -> Priv\nup p =\n    if p.x > 1 then\n        { p | x = p.x + 1 }\n\n    else\n        p\n\n\nget : Priv -> Int\nget p =\n    p.x\n'},
 [('Core', 'type alias Priv =', 'type alias Secret ='), ('Core', 'mk : Int -> Priv', 'mk : Int -> Secret'), ('Core', 'up : Priv -> Priv', 'up : Secret -> Secret'), ('Core', 'get : Priv -> Int', 'get : Secret -> Int')])

# union declaration contains an expanded alias of a third module
UN = {
 'A': main(['Box', 'Far', 'Rec'], '''
results : Int -> List String
results n =
    [ String.fromInt (Far.go n), String.fromInt (Far.cl (Box.shut n)), String.fromInt (Rec.x (Rec.mk n)) ]
'''),
 'Rec': 'module Rec exposing (R, mk, x)\n\n\ntype alias R =\n    { x : Int }\n\n\nmk : Int -> R\nmk n =\n    { x = n }\n\n\nx : R -> Int\nx r =\n    r.x\n',
 'Box': 'module Box exposing (Open(..), Shut, dflt, get, shut)\n\nimport Rec\n\n\ntype Open\n    = OpenR Rec.R\n    | OpenN Int\n\n\ntype Shut\n    = ShutR Rec.R\n    | ShutN\n\n\ndflt : Int -> Open\ndflt n =\n    if n > 2 then\n        OpenR (Rec.mk n)\n\n    else\n        OpenN n\n\n\nshut : Int -> Shut\nshut n =\n    if n > 2 then\n        ShutR (Rec.mk n)\n\n    else\n        ShutN\n\n\nget : Shut -> Int\nget s =\n    case s of\n        ShutR r ->\n            Rec.x r\n\n        ShutN ->\n            0\n',
 'Far': 'module Far exposing (cl, go)\n\nimport Box\nimport Opq\n\n\ngo : Int -> Int\ngo n =\n    case Box.dflt n of\n        Box.OpenN k ->\n            k\n\n        _ ->\n            1\n\n\ncl : Box.Shut -> Int\ncl s =\n    Opq.thru s\n',
 'Opq': 'module Opq exposing (thru)\n\nimport Box\n\n\nthru : Box.Shut -> Int\nthru s =\n    Box.get s + 1\n'}
C['unionalias'] = small('alias Rec.R gets a field; Box has it inside constructors; Far matches on Box.Open with a wildcard (does not import Rec); Opq only names the closed Box.Shut', UN, [('Rec', '{ x : Int }', '{ x : Int, y : Int }'), ('Rec', '{ x = n }', '{ x = n, y = 2 }')])

# opaque wrapper as the cure
C['wrapped'] = small('as "field", but Model is a closed custom type around the record', {
 'A': main(['Core', 'Far'], '''
results : Int -> List String
results n =
    [ String.fromInt (Core.get (Far.go (Core.mk n))) ]
'''),
 'Far': 'module Far exposing (go)\n\nimport Mid\n\n\ngo m =\n    Mid.pass (Mid.pass m)\n',
 'Mid': 'module Mid exposing (pass)\n\nimport Core\n\n\npass : Core.M -> Core.M\npass m =\n    if Core.get m > 100000 then\n        pass (Core.up m)\n\n    else\n        Core.up m\n',
 'Core': 'module Core exposing (M, get, mk, up)\n\n\ntype M\n    = M { x : Int, z : Int }\n\n\nmk : Int -> M\nmk n =\n    M { x = n, z = 3 }\n\n\nup : M -> M\nup (M r) =\n    M { r | x = r.x + 1 }\n\n\nget : M -> Int\nget (M r) =\n    r.x + r.z\n'},
 [('Core', '{ x : Int, z : Int }', '{ x : Int, y : Int, z : Int }'), ('Core', '{ x = n, z = 3 }', '{ x = n, y = 1, z = 3 }')])

# names asked in vain and clashes
CL = {
 'A': main(['Ex exposing (..)', 'Ey exposing (..)'], '''
helper : Int -> Int
helper k =
    k * 2


results : Int -> List String
results n =
    [ String.fromInt (foo n + helper n + bar n) ]
'''),
 'Ex': 'module Ex exposing (..)\n\n\nfoo : Int -> Int\nfoo n =\n    n + 1\n',
 'Ey': 'module Ey exposing (..)\n\n\nbar : Int -> Int\nbar n =\n    n + 3\n'}
C['vain'] = small('Ey gets a PRIVATE-looking function with the name of a function of A itself; exposing (..) on both sides', CL, [('Ey', 'bar : Int', 'helper : Int -> Int\nhelper k =\n    k\n\n\nbar : Int')])
C['clash'] = small('Ey gets a function with the name that A takes from Ex', CL, [('Ey', 'bar : Int', 'foo : Int -> Int\nfoo k =\n    k\n\n\nbar : Int')])
C['nonclash'] = small('Ey gets a function that A never names', CL, [('Ey', 'bar : Int', 'zork : Int -> Int\nzork k =\n    k\n\n\nbar : Int')])

# inferred numbers: annotation narrows
C['narrow'] = chain('an inferred type gets more general: noAnn no longer forces Int', [('Core', 'noAnn n =\n    n + 1 + String.length "a"', 'noAnn n =\n    n + 1 + 1')])

# user alias of a kernel function: is the header of the definitions file touched?
C['kalias'] = small('a new unused top-level alias of a kernel function in user code (toUp = Char.toUpper)', {
 'A': main(['Al', 'Mid'], '''
results : Int -> List String
results n =
    [ Mid.conv n "abc", String.fromInt (Al.one n) ]
'''),
 'Mid': 'module Mid exposing (conv)\n\n\nconv : Int -> String -> String\nconv n s =\n    if n <= 0 then\n        s\n\n    else\n        conv (n - 1) (String.map Char.toUpper s)\n',
 'Al': 'module Al exposing (..)\n\n\none : Int -> Int\none n =\n    n + 1\n'},
 [('Al', 'one : Int', 'toUp : Char -> Char\ntoUp =\n    Char.toUpper\n\n\none : Int')])

# alias chain over three unedited modules
C['aliaschain'] = small('P1.f = P2.f = P3.f = P4.g1; the edit makes P3.f name P4.g2. A names only P1.f', {
 'A': main(['P1'], '''
results : Int -> List String
results n =
    [ String.fromInt (P1.f n 7) ]
'''),
 'P1': 'module P1 exposing (f)\n\nimport P2\n\n\nf : Int -> Int -> Int\nf =\n    P2.f\n',
 'P2': 'module P2 exposing (f)\n\nimport P3\n\n\nf : Int -> Int -> Int\nf =\n    P3.f\n',
 'P3': 'module P3 exposing (f)\n\nimport P4\n\n\nf : Int -> Int -> Int\nf =\n    P4.g1\n',
 'P4': 'module P4 exposing (g1, g2)\n\n\ng1 : Int -> Int -> Int\ng1 a b =\n    if a <= 0 then\n        b\n\n    else\n        g1 (a - 1) (b + a)\n\n\ng2 : Int -> Int -> Int\ng2 a b =\n    if a <= 0 then\n        b\n\n    else\n        g2 (a - 1) (b * a)\n'},
 [('P3', '    P4.g1', '    P4.g2')])

# arity of a returned-function definition, read by callers
AR = lambda: {
 'A': main(['Mid', 'Core'], '''
results : Int -> List String
results n =
    List.map (\\\\h -> String.fromInt (h n)) (Mid.fs n)
'''.replace('\\\\\\\\', '\\\\').replace('\\\\h', '\\h')),
 'Mid': 'module Mid exposing (fs)\n\nimport Core\n\n\nfs : Int -> List (Int -> Int)\nfs k =\n    [ Core.mk k, Core.mk (k + 1) ]\n',
 'Core': 'module Core exposing (mk)\n\n\nslow : Int -> Int\nslow n =\n    if n <= 0 then\n        1\n\n    else\n        slow (n - 1) + n * n * n\n\n\nmk : Int -> Int -> Int\nmk a =\n    \\b -> b + a\n'}
C['arity'] = small('Core.mk a = \\b -> ... gets a slow let before the inner lambda, so its arity goes from 2 to 1; Mid uses it partially applied', AR(), [('Core', '    \\b -> b + a', '    let\n        big =\n            slow a\n    in\n    \\b -> b + big')])
# cycle: group handle name
C['cyclehandle'] = small('a new private function joins the recursive group of Core.f, with a name that sorts first', {
 'A': main(['Core'], '''
results : Int -> List String
results n =
    [ String.fromInt (Core.f n) ]
'''),
 'Core': 'module Core exposing (f)\n\n\nf : Int -> Int\nf n =\n    if n <= 0 then\n        1\n\n    else\n        g (n - 1) + 1\n\n\ng : Int -> Int\ng n =\n    if n <= 0 then\n        2\n\n    else\n        f (n - 2) * 3\n'},
 [('Core', '        f (n - 2) * 3', '        aa (n - 2) * 3\n\n\naa : Int -> Int\naa n =\n    if n <= 0 then\n        5\n\n    else\n        f (n - 1)')])
C['newuniv'] = chain('control: nothing but a literal in noAnn', [('Core', 'n + 1 + String.length "a"', 'n + 2 + String.length "a"')])
