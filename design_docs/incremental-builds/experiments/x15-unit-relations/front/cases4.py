import sys
sys.path.insert(0, '/tmp/rel'); sys.path.insert(0, '/tmp/rel/front')
from h import main
import cases as K
CASES = {}
C = CASES
def small(what, mods, edit, **kw): return dict(what=what, mods=mods, edit=edit, **kw)
TV = {
 'A': main(['Far'], '''
results : Int -> List String
results n =
    List.map String.fromInt (Far.g n [ 1, 2 ])
'''),
 'Far': 'module Far exposing (g)\n\nimport Mid\n\n\ng x xs =\n    Mid.g x (Mid.g x xs)\n',
 'Mid': 'module Mid exposing (g)\n\nimport Core\n\n\ng x xs =\n    Core.generic x (Core.generic x xs)\n',
 'Core': 'module Core exposing (generic)\n\n\ngeneric : a -> List a -> List a\ngeneric x xs =\n    x :: List.reverse xs\n'}
C['tvarchain'] = small('type variable a -> elem in Core.generic; Mid.g and Far.g are exported WITHOUT annotation', TV, [('Core', 'generic : a -> List a -> List a', 'generic : elem -> List elem -> List elem')])
TV2 = dict(TV); TV2['Mid'] = TV['Mid'].replace('g x xs =', 'g : a -> List a -> List a\ng x xs =')
C['tvarchain_ann'] = small('the same with an annotation on Mid.g', TV2, C['tvarchain']['edit'])
FO = {
 'A': main(['Mid'], '''
results : Int -> List String
results n =
    [ String.fromInt (Mid.build n).x ]
'''),
 'Mid': 'module Mid exposing (build)\n\nimport Core\n\n\nbuild n =\n    Core.R n 5\n',
 'Core': 'module Core exposing (R)\n\n\ntype alias R =\n    { x : Int, y : Int }\n'}
C['fieldorder_ctor'] = small('the fields of R change places and Mid uses the record constructor R n 5', FO, [('Core', '{ x : Int, y : Int }', '{ y : Int, x : Int }')])
# extra module nobody imports; a private helper inlined; a definition that only the edited module calls
C['ownalias'] = K.chain('Mid.pass becomes point-free (an alias of Core.touch); its annotation stays', [('Mid', 'pass m =\n    Core.touch m', 'pass =\n    Core.touch')])
C['ownalias_dev'] = dict(C['ownalias'], flags=[])
C['field_dev'] = dict(K.CASES['field'], flags=[])
C['constr'] = small('Y.f x = (x, x) becomes generic over comparable: the super class of a variable changes', {
 'A': main(['Mid'], '''
results : Int -> List String
results n =
    List.map String.fromInt (Mid.s [ n, 2 ])
'''),
 'Mid': 'module Mid exposing (s)\n\nimport Core\n\n\ns xs =\n    Core.f xs\n',
 'Core': 'module Core exposing (f)\n\n\nf xs =\n    List.reverse xs\n'},
 [('Core', 'List.reverse xs', 'List.sort xs')])
PORTY = {
 'A': main(['Mid'], '''
results : Int -> List String
results n =
    [ String.fromInt (Mid.s n) ]
'''),
 'Mid': 'module Mid exposing (s)\n\n\ns : Int -> Int\ns n =\n    n + 1\n'}
C['unreach'] = small('Mid gets a top-level value that does not terminate/crash checks only: Debug.todo in an unused definition, optimized', PORTY, [('Mid', '    n + 1\n', '    n + 1\n\n\nt : Int\nt =\n    Debug.todo "x"\n')])
