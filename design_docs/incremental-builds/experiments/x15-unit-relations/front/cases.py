import sys
sys.path.insert(0, '/tmp/rel')
from h import main
CASES = {}

# ---------- a chain Core <- Mid <- Far <- A.  Far imports only Mid; A imports Far only (and Core where said).
CORE = '''module Core exposing (Model, Shape(..), Opaque, make, touch, name, area, generic, viaHelper, noAnn, secret, mk, un)


type alias Model =
    { count : Int, label : String }


type Shape
    = Circle Int
    | Square Int


type Opaque
    = Op Int
    | Oq


type Hidden
    = Hidden Int


make : Int -> Model
make n =
    { count = n, label = "x" }


touch : Model -> Model
touch m =
    { m | count = m.count + 1 }


name : Model -> String
name m =
    m.label ++ String.fromInt m.count


area : Shape -> Int
area s =
    case s of
        Circle n ->
            n * 3

        Square n ->
            n * n


generic : a -> List a -> List a
generic x xs =
    x :: List.reverse xs


helper : item -> List item -> List item
helper x xs =
    x :: xs


viaHelper x xs =
    helper x xs


noAnn n =
    n + 1 + String.length "a"


secret : Int -> Hidden
secret n =
    Hidden n


mk : Int -> Opaque
mk n =
    if n > 3 then
        Op n

    else
        Oq


un : Opaque -> Int
un o =
    case o of
        Op n ->
            n

        Oq ->
            0
'''
MID = '''module Mid exposing (pass, passAll, inferredPass, gen, plain, shape, hid, opq)

import Core


pass : Core.Model -> Core.Model
pass m =
    Core.touch m


passAll : List Core.Model -> List Core.Model
passAll ms =
    List.map Core.touch ms


inferredPass m =
    Core.touch (Core.touch m)


gen : Int -> List Int
gen n =
    Core.generic n (Core.viaHelper n [ n, 2 ])


plain : Int -> Int
plain n =
    Core.noAnn n + 2


shape : Int -> Int
shape n =
    Core.area (Core.Circle n)


hid : Int -> Int
hid n =
    let
        _ =
            Core.secret n
    in
    n


opq : Int -> Core.Opaque
opq n =
    Core.mk (n + 1)
'''
FAR = '''module Far exposing (twice, only, sh)

import Mid


twice m =
    Mid.pass (Mid.inferredPass m)


only : Int -> Int
only n =
    Mid.plain n + List.length (Mid.gen n) + Mid.hid n


sh : Int -> Int
sh n =
    Mid.shape n
'''
AA = main(['Core', 'Far', 'Mid'], '''
results : Int -> List String
results n =
    [ Core.name (Far.twice (Core.make n))
    , String.fromInt (Far.only n + Far.sh n)
    , String.fromInt (Core.un (Mid.opq n))
    , String.fromInt (List.length (Mid.passAll [ Core.make n, Core.make 2 ]))
    ]
''')
def chain(what, edit): return dict(what=what, mods={'A': AA, 'Core': CORE, 'Mid': MID, 'Far': FAR}, edit=edit)
C = CASES
C['comment'] = chain('a comment line above a definition of Core', [('Core', 'touch : Model', '{-| doc -}\ntouch : Model')])
C['newexport'] = chain('an unused new export', [('Core', ', mk, un)', ', mk, un, extra)'), ('Core', 'mk : Int', 'extra : Int\nextra =\n    3\n\n\nmk : Int')])
C['newprivate'] = chain('a new private function', [('Core', 'mk : Int', 'extra : Int\nextra =\n    3\n\n\nmk : Int')])
C['newtype'] = chain('a new exposed type', [('Core', ', mk, un)', ', mk, un, New(..))'), ('Core', 'type Hidden', 'type New\n    = New\n\n\ntype Hidden')])
C['annsame'] = chain('noAnn gets the annotation that was inferred', [('Core', 'noAnn n =', 'noAnn : Int -> Int\nnoAnn n =')])
C['helpervar'] = chain('the type variable of a PRIVATE annotated helper gets another name; viaHelper has no annotation', [('Core', 'helper : item -> List item -> List item', 'helper : thing -> List thing -> List thing')])
C['tvar'] = chain('type variable a -> elem in the annotation of an exported function', [('Core', 'generic : a -> List a -> List a', 'generic : elem -> List elem -> List elem')])
C['field'] = chain('Model gets a field; Mid and Far never touch a field; Far does not import Core', [('Core', 'label : String }', 'label : String, extra : Int }'), ('Core', 'label = "x" }', 'label = "x", extra = 1 }')])
C['fieldorder'] = chain('the fields of Model in another order', [('Core', '{ count : Int, label : String }', '{ label : String, count : Int }')])
C['fieldrename'] = chain('a field of Model gets another name of the same order', [('Core', '{ count : Int, label : String }', '{ count : Int, title : String }'), ('Core', 'label = "x" }', 'title = "x" }'), ('Core', 'm.label ++', 'm.title ++')])
C['newctor'] = chain('Shape(..) gets a constructor; Mid only builds Circle', [('Core', '    | Square Int\n\n\ntype Opaque', '    | Square Int\n    | Tri Int\n\n\ntype Opaque'), ('Core', '            n * n\n', '            n * n\n\n        Tri n ->\n            n\n')])
C['opaquector'] = chain('the closed type Opaque gets a constructor', [('Core', '    | Oq\n', '    | Oq\n    | Or Int\n'), ('Core', '        Oq ->\n            0\n', '        Oq ->\n            0\n\n        Or n ->\n            n\n')])
C['hiddenctor'] = chain('the private type Hidden, used in the exposed signature of secret, gets a constructor', [('Core', '    = Hidden Int\n', '    = Hidden Int\n    | Hid2\n')])
C['expose_ctors'] = chain('Opaque becomes Opaque(..) in the exposing list; nobody uses it', [('Core', 'Opaque, make', 'Opaque(..), make')])
C['exposingall'] = chain('the exposing list becomes (..)', [('Core', 'exposing (Model, Shape(..), Opaque, make, touch, name, area, generic, viaHelper, noAnn, secret, mk, un)', 'exposing (..)')])
C['selfrec'] = chain('Core.touch becomes recursive (never at run time different type)', [('Core', '    { m | count = m.count + 1 }', '    if m.count == 99 then\n        touch { m | count = 0 }\n\n    else\n        { m | count = m.count + 1 }')])
C['pointfree'] = chain('noAnn written point-free', [('Core', 'noAnn n =\n    n + 1 + String.length "a"', 'noAnn =\n    \\n -> n + 1 + String.length "a"')])
