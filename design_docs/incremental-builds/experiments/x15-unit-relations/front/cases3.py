import sys
sys.path.insert(0, '/tmp/rel'); sys.path.insert(0, '/tmp/rel/front')
from h import main
import cases as K
CASES = {}
C = CASES
def small(what, mods, edit, **kw): return dict(what=what, mods=mods, edit=edit, **kw)
two = K.CORE.replace('    = Hidden Int\n', '    = Hidden Int\n    | Hid2\n'); assert two != K.CORE
C['hid2to3'] = dict(what='true control for hiddenctor: the private type has two constructors in the BASE and gets a third', mods={'A': K.AA, 'Core': two, 'Mid': K.MID, 'Far': K.FAR}, edit=[('Core', '    | Hid2\n', '    | Hid2\n    | Hid3 Int\n')])

# _dbgN: program-wide counter of TypedDebugValues
DB = {
 'A': main(['Aa', 'Zz'], '''
results : Int -> List String
results n =
    Zz.shows [ n, 2 ] ++ [ String.fromInt (Aa.f n) ]
'''),
 'Aa': 'module Aa exposing (..)\n\n\nf : Int -> Int\nf n =\n    n + 1\n',
 'Zz': 'module Zz exposing (shows)\n\n\nshows : List Int -> List String\nshows xs =\n    List.map Debug.toString xs\n'}
DBE = [('Aa', '    n + 1\n', '    n + 1\n\n\nunusedShow : List Int -> List String\nunusedShow xs =\n    List.map Debug.toString xs\n')]
C['dbg_debug'] = small('Aa gets an UNUSED function with a Debug.toString used as a value; Zz is unrelated (--optimize --debug)', DB, DBE, flags=['--optimize', '--debug'])
C['dbg_dev'] = small('the same in dev mode', DB, DBE, flags=[])

# lambda set of an argument that passes through unedited modules; and eta decision at depth 2
C['eta2'] = small('X = A calls Y.f x = Z.g x (partial); body of Z.g grows past the eta threshold', {
 'A': main(['Y'], '''
results : Int -> List String
results n =
    List.map String.fromInt (List.map (Y.f n) [ 1, 2 ])
'''),
 'Y': 'module Y exposing (f)\n\nimport Z\n\n\nf : Int -> Int -> Int\nf a =\n    Z.g (a + 1)\n',
 'Z': 'module Z exposing (g)\n\n\ng : Int -> Int -> Int\ng a =\n    if a > 100 then\n        \\b -> b + a\n\n    else\n        \\b -> b * a\n'},
 [('Z', '\\b -> b * a', 'let\n            k =\n                List.sum (List.range a 9) + List.sum (List.range a 8) + List.sum (List.range a 7) + List.sum (List.range a 6) + List.sum (List.range a 5)\n        in\n        \\b -> b * a + k')])

# wild-card matched union, constructor order
WC = {
 'A': main(['Col', 'Use'], '''
results : Int -> List String
results n =
    [ String.fromInt (Use.go (Col.pick n)), String.fromInt (Use.thru (Col.pick n)) ]
'''),
 'Col': 'module Col exposing (Col(..), pick)\n\n\ntype Col\n    = Red\n    | Green\n    | Blue\n\n\npick : Int -> Col\npick n =\n    if n > 2 then\n        Red\n\n    else\n        Blue\n',
 'Use': 'module Use exposing (go, thru)\n\nimport Col exposing (Col(..))\nimport Pas\n\n\ngo : Col -> Int\ngo c =\n    case c of\n        Red ->\n            1\n\n        _ ->\n            2\n\n\nthru : Col -> Int\nthru c =\n    Pas.p c\n',
 'Pas': 'module Pas exposing (p)\n\nimport Col exposing (Col)\n\n\np : Col -> Int\np c =\n    if c == Col.pick 3 then\n        4\n\n    else\n        5\n'}
C['enumadd'] = small('an enum gets a constructor at the END; Use matches with a wildcard, Pas only names the type and compares with ==', WC, [('Col', '    | Blue\n', '    | Blue\n    | White\n')])
C['enumorder'] = small('two constructors of an enum change places', WC, [('Col', '    = Red\n    | Green\n    | Blue\n', '    = Green\n    | Red\n    | Blue\n')])
C['enumbroken'] = small('a constructor of an enum gets an argument (Enum -> Normal)', WC, [('Col', '    | Green\n', '    | Green Int\n')])
# exhaustiveness: importer without wildcard fails
EX = dict(WC); EX['Use'] = WC['Use'].replace('        _ ->\n            2\n', '        Green ->\n            2\n\n        Blue ->\n            3\n')
C['nonexh'] = small('a constructor is added and an importer has no wildcard', EX, [('Col', '    | Blue\n', '    | Blue\n    | White\n')])
C['local'] = K.chain('a local variable of a Core function gets another name', [('Core', 'noAnn n =\n    n + 1 +', 'noAnn k =\n    k + 1 +')])
# ports / flags validity through an alias
C['importcycle'] = K.chain('Core imports Far: import cycle', [('Core', 'label : String }\n\n\ntype Shape', 'label : String }\n\n\ntype Shape'.replace('label', 'label')), ]) if False else K.chain('noop edit: whitespace at the end', [('Core', '        Oq ->\n            0\n', '        Oq ->\n            0\n\n\n')])
C['dbg_both'] = small('as dbg_debug, and Zz gets only a comment', DB, DBE + [('Zz', 'shows : List', '-- c\nshows : List')], flags=['--optimize', '--debug'])
C['dbg_zz'] = small('control: only the comment in Zz', DB, [('Zz', 'shows : List', '-- c\nshows : List')], flags=['--optimize', '--debug'])
