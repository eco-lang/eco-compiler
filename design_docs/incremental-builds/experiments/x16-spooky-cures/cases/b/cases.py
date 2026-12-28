import sys, copy, importlib.util; sys.path.insert(0, '/tmp/rel')
from h import main
_s = importlib.util.spec_from_file_location('opt', '/tmp/rel/opt/cases.py'); O = importlib.util.module_from_spec(_s); _s.loader.exec_module(O)
CASES = {}
RUN = '''module Mid exposing (run)


run : (Int -> Int) -> Int -> Int -> Int
run f n acc =
    if n <= 0 then
        acc

    else
        f n + run f (n - 1) (acc + run f (n - 3) 1)
'''
LIB = '''module Lib exposing (inc, wrap)


inc : Int -> Int
inc x =
    if x > 100 then
        inc (x - 7)

    else
        x + 1


wrap : (Int -> Int) -> Int -> (Int -> Int)
wrap k n =
    \\x -> k x + n
'''
BAS = '''module Bas exposing (go)

import Lib
import Mid


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        Mid.run (Lib.wrap Lib.inc n) n 0
'''
A2 = main(['Bas', 'Oth'], '''
results : Int -> List String
results n =
    [ String.fromInt (Bas.go n), String.fromInt (Oth.go n) ]
''')
GROW = '''module Oth exposing (go)

import Lib


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        %s


grow : (Int -> Int) -> Int -> Int
grow f i =
    if i <= 0 then
        f i

    else
        grow (%s) (i - 1)
'''
CASES['tie'] = dict(what='Oth starts to wrap a function value again and again (recursion through a function value). Mid.run and Bas are not edited.',
  mods={'A': A2, 'Lib': LIB, 'Mid': RUN, 'Bas': BAS, 'Oth': GROW % ('grow (Lib.wrap Lib.inc 3) n', 'f')},
  edit=[('Oth', 'grow (f)', 'grow (Lib.wrap f i)')])
CASES['tie-ctl'] = dict(what='control: Oth wraps once more, without recursion',
  mods={'A': A2, 'Lib': LIB, 'Mid': RUN, 'Bas': BAS, 'Oth': GROW % ('grow (Lib.wrap Lib.inc 3) n', 'f')},
  edit=[('Oth', '(Lib.wrap Lib.inc 3) n', '(Lib.wrap Lib.inc 4) n')])
REP_CFG = {'mono': {'lss': {'report': True, 'census': True}}}
LIB2 = LIB.replace('''wrap k n =
    \\\\x -> k x + n
''', '''wrap k n =
    let
        m =
            if n > 50 then
                n * 2

            else
                n + 7
    in
    \\\\x -> k x + m
'''.replace('\\\\\\\\', '\\\\')) if False else LIB.replace('    \\x -> k x + n\n', '    let\n        m =\n            if n > 50 then\n                n * 2\n\n            else\n                n + 7\n    in\n    \\x -> k x + m\n')
assert LIB2 != LIB
for a in ('tie', 'tie-ctl'):
    c = copy.deepcopy(CASES[a]); c['mods']['Lib'] = LIB2; CASES[a + '2'] = c
    d = copy.deepcopy(c); d['config'] = REP_CFG; CASES[a + '2r'] = d
TW = '''module Oth exposing (go)

import Lib


go : Int -> Int
go n =
    if n > 100 then
        go (n - 1)

    else
        %s
'''
c = dict(what='Oth wraps a function that is already wrapped: Lib.wrap (Lib.wrap Lib.inc 3) 4. Before, it wrapped once. Mid.run and Bas are not edited.',
  mods={'A': A2, 'Lib': LIB2, 'Mid': RUN, 'Bas': BAS, 'Oth': TW % 'Lib.wrap Lib.inc 3 n'},
  edit=[('Oth', 'Lib.wrap Lib.inc 3 n', 'Lib.wrap (Lib.wrap Lib.inc 3) 4 n')])
CASES['tie3'] = c
d = copy.deepcopy(c); d['config'] = REP_CFG; CASES['tie3r'] = d
DRV = '''module Drv exposing (drive)


drive : ((Int -> Int) -> Int -> Int) -> (Int -> Int) -> Int -> Int
drive h f n =
    if n <= 0 then
        f n

    else
        f n + h f (n - 1) * drive h f (n - 2)
'''
LIB3 = '''module Lib exposing (inc, stop, tw)

import Drv


inc : Int -> Int
inc x =
    if x > 100 then
        inc (x - 7)

    else
        x + 1


stop : (Int -> Int) -> Int -> Int
stop f n =
    if n > 50 then
        stop f (n - 9)

    else
        f n


tw : ((Int -> Int) -> Int -> Int) -> (Int -> Int) -> Int -> Int
tw h k a =
    if a > 40 then
        tw h k (a - 5)

    else
        Drv.drive h (\\x -> k x + a) a
'''
c = dict(what='Oth passes Lib.tw to itself as a function value: recursion through a function value. Before, it passed Lib.stop as Bas does. Drv.drive, Lib and Bas are not edited.',
  mods={'A': A2, 'Lib': LIB3, 'Drv': DRV, 'Bas': TW.replace('module Oth', 'module Bas') % 'Lib.tw Lib.stop Lib.inc n', 'Oth': TW % 'Lib.tw Lib.stop Lib.inc (n + 1)'},
  edit=[('Oth', 'Lib.tw Lib.stop Lib.inc (n + 1)', 'Lib.tw (Lib.tw Lib.stop) Lib.inc (n + 1)')])
CASES['tie4'] = c
d = copy.deepcopy(c); d['config'] = REP_CFG; CASES['tie4r'] = d
LIB5 = '''module Lib exposing (Box(..), inc, tw)

import Mid


type Box
    = Box Int (Int -> Int)


inc : Int -> Int
inc x =
    if x > 100 then
        inc (x - 7)

    else
        x + 1


tw : (Int -> Int) -> Int -> Box
tw k a =
    if a > 40 then
        tw k (a - 5)

    else
        mk (\\x -> k x + a) a


mk : (Int -> Int) -> Int -> Box
mk l a =
    if a > 90 then
        mk l (a - 1)

    else
        Box (Mid.run l a 0) l
'''
ONE = '''case Lib.tw Lib.inc n of
            Lib.Box r _ ->
                r'''
ONE1 = ONE.replace('Lib.inc n', 'Lib.inc (n + 1)')
TWO = '''case Lib.tw Lib.inc (n + 1) of
            Lib.Box r f ->
                case Lib.tw f n of
                    Lib.Box s _ ->
                        r + s'''
c = dict(what='Oth takes the wrapped function out of a Box and gives it back to Lib.tw, which wraps it again. Mid.run, Lib and Bas are not edited.',
  mods={'A': A2, 'Lib': LIB5, 'Mid': RUN, 'Bas': TW.replace('module Oth', 'module Bas') % ONE, 'Oth': TW % ONE1},
  edit=[('Oth', ONE1, TWO)])
CASES['tie5'] = c
d = copy.deepcopy(c); d['config'] = REP_CFG; CASES['tie5r'] = d
_s2 = importlib.util.spec_from_file_location('mono', '/tmp/rel/mono/cases.py'); M = importlib.util.module_from_spec(_s2); _s2.loader.exec_module(M)
c = copy.deepcopy(M.CASES['mutie']); CASES['mutie'] = c
d = copy.deepcopy(c); d['config'] = REP_CFG; CASES['mutier'] = d
d = copy.deepcopy(M.CASES['mutie2']); d['config'] = REP_CFG; CASES['mutie2r'] = d
for q in ('hof2', 'papres', 'rep6i', 'rep6-ctli', 'rep7', 'arity-set'):
    CASES[q] = copy.deepcopy(O.CASES[q])
    d = copy.deepcopy(O.CASES[q]); cfg = json.loads(json.dumps(d.get('config', {}))) if False else copy.deepcopy(d.get('config', {})); cfg.setdefault('mono', {})['lss'] = REP_CFG['mono']['lss']; d['config'] = cfg; CASES[q + 'r'] = d
# self application of a global: R44
RUNH = '''module Mid exposing (run)


run : ((Int -> Int) -> Int -> Int) -> (Int -> Int) -> Int -> Int -> Int
run h f n acc =
    if n <= 0 then
        acc

    else
        h f n + run h f (n - 1) (acc + run h f (n - 3) 1)
'''
LIBA = '''module Lib exposing (app, inc)


inc : Int -> Int
inc x =
    if x > 100 then
        inc (x - 7)

    else
        x + 1


app : (a -> b) -> a -> b
app f x =
    f x
'''
def two(name, what, lib, bas, o1, o2, mid=RUNH):
    B = TW.replace('module Oth', 'module Bas').replace('import Lib\n', 'import Lib\nimport Mid\n') % bas
    c = dict(what=what, mods={'A': A2, 'Lib': lib, 'Mid': mid, 'Bas': B, 'Oth': TW % o1}, edit=[('Oth', o1, o2)])
    CASES[name] = c; d = copy.deepcopy(c); d['config'] = REP_CFG; CASES[name + 'r'] = d
two('self1', 'Oth applies Lib.app to itself. Bas passes Lib.app to Mid.run. Mid.run, Lib and Bas are not edited.', LIBA, 'Mid.run Lib.app Lib.inc n 0', 'Lib.app Lib.inc n', 'Lib.app Lib.app Lib.inc n')
LIBS = LIBA.replace('(app, inc)', '(app, inc, k, s)') + '''

k : a -> b -> a
k a _ =
    a


s : (a -> b -> c) -> (a -> b) -> a -> c
s bf uf x =
    bf x (uf x)
'''
RUNS = RUNH.replace('((Int -> Int) -> Int -> Int) -> (Int -> Int)', '((Int -> Int -> Int) -> (Int -> Int) -> Int -> Int) -> (Int -> Int)').replace('h f n +', 'h (\\a b -> a + b * 2) f n +')
two('self2', 'Oth writes s (k s) k. Bas passes Lib.s to Mid.run. Mid.run, Lib and Bas are not edited.', LIBS, 'Mid.run Lib.s Lib.inc n 0', 'Lib.s (\\a b -> a - b) Lib.inc n', 'Lib.s (Lib.k Lib.s) Lib.k Lib.inc Lib.inc n', RUNS)
two('self3', 'Oth applies s to s. Bas passes Lib.s to Mid.run. Mid.run, Lib and Bas are not edited.', LIBS, 'Mid.run Lib.s Lib.inc n 0', 'Lib.s (\\a b -> a - b) Lib.inc n', 'Lib.s Lib.s (\\bf y -> bf y 1) (\\a b -> a - b) n', RUNS)
LIBB = LIBS.replace('(app, inc, k, s)', '(app, b, inc, k, s)') + '''

b : (b -> c) -> (a -> b) -> a -> c
b f g y =
    s (k s) k f g y
'''
two('self4', 'Oth calls Lib.b, which is written with s (k s) k. Bas passes Lib.s to Mid.run. Mid.run, Lib and Bas are not edited.', LIBB, 'Mid.run Lib.s Lib.inc n 0', 'Lib.s (\\a b -> a - b) Lib.inc n', 'Lib.b Lib.inc Lib.inc n', RUNS)
LIBU = '''module Lib exposing (b, inc, k, s)


k a _ =
    a


s bf uf x =
    bf x (uf x)


b f g y =
    s (k s) k f g y


inc : Int -> Int
inc x =
    if x > 100 then
        inc (x - 7)

    else
        x + 1
'''
two('self5', 'As self4, with no type annotations in Lib.', LIBU, 'Mid.run Lib.s Lib.inc n 0', 'Lib.s (\\a b -> a - b) Lib.inc n', 'Lib.b Lib.inc Lib.inc n', RUNS)
A3 = main(['Bas', 'Oth'], '''
results : Int -> List String
results n =
    [ String.fromInt (Oth.go n), String.fromInt (Bas.go n) ]
''')
for q in ('self4', 'self5'):
    for t in ('', 'r'):
        CASES[q + 'x' + t] = copy.deepcopy(CASES[q + t]); CASES[q + 'x' + t]['mods']['A'] = A3
RUNP = RUNS.replace('(h (', '(h (')
two('self7', 'Oth starts to use Lib.s in an ordinary way. Bas uses Lib.b (written with s (k s) k) and passes Lib.s to Mid.run. Mid.run, Lib and Bas are not edited.', LIBU, 'Lib.b Lib.inc Lib.inc n + Mid.run Lib.s Lib.inc n 0', 'Lib.inc n', 'Lib.s (\\a b -> a - b) Lib.inc n', RUNS)
two('self8', 'As self7, the other order in Bas.', LIBU, 'Mid.run Lib.s Lib.inc n 0 + Lib.b Lib.inc Lib.inc n', 'Lib.inc n', 'Lib.s (\\a b -> a - b) Lib.inc n', RUNS)
for q in ('self7', 'self8'):
    for t in ('', 'r'):
        CASES[q + 'x' + t] = copy.deepcopy(CASES[q + t]); CASES[q + 'x' + t]['mods']['A'] = A3
LIBT = '''module Lib exposing (inc, tw)

import Mid


inc : Int -> Int
inc x =
    if x > 100 then
        inc (x - 7)

    else
        x + 1


tw : Int -> Int -> Int
tw k n =
    Mid.run (\\x -> if k > 5 then x * k + n else inc x + k) n 0
'''
two('copy1', 'Oth starts to call Lib.tw with a constant, so the copy of the lambda made by inlining gets another body. Mid.run, Lib and Bas are not edited.', LIBT, 'Lib.tw n n', 'Lib.inc n', 'Lib.tw 7 n', RUN)
two('copy2', 'Oth starts to call Lib.tw with a variable: an equal copy.', LIBT, 'Lib.tw n n', 'Lib.inc n', 'Lib.tw (n + 1) n', RUN)
for q in ('copy1', 'copy2'):
    for t in ('', 'r'):
        d = copy.deepcopy(CASES[q + t]); d['config'] = dict(d.get('config') or {}, inline={'postMonoThreshold': 40}); CASES[q + 'i' + t] = d
LIBM = LIBT.replace('tw : Int ->', 'tw : Maybe Int ->').replace('(\\x -> if k > 5 then x * k + n else inc x + k)', '(\\x -> case k of\n        Just j -> x * j + n\n        Nothing -> inc x + n)')
LIBO = LIBT.replace('tw : Int ->', 'tw : Bool ->').replace('(\\x -> if k > 5 then x * k + n else inc x + k)', '(\\x -> if k then x * 3 + n else inc x + n)')
two('copy3', 'Oth starts to call Lib.tw with a known constructor.', LIBM, 'Lib.tw (if n > 3 then Just n else Nothing) n', 'Lib.inc n', 'Lib.tw (Just n) n', RUN)
two('copy4', 'Oth starts to call Lib.tw with a known Bool.', LIBO, 'Lib.tw (n > 3) n', 'Lib.inc n', 'Lib.tw True n', RUN)
for q in ('copy3', 'copy4'):
    for t in ('', 'r'):
        d = copy.deepcopy(CASES[q + t]); d['config'] = dict(d.get('config') or {}, inline={'postMonoThreshold': 40}); CASES[q + 'i' + t] = d
# R37 where the declared type does fix the instance: Lib.add : Int -> Int -> Int
LIBF = '''module Lib exposing (add, fst3, inc)


inc : Int -> Int
inc x =
    if x > 100 then
        inc (x - 7)

    else
        x + 1


add : Int -> Int -> Int
add a b =
    if a > 50 then
        add (a - 9) b

    else
        a * 3 + b


fst3 : a -> Int -> Int
fst3 a n =
    if n > 50 then
        fst3 a (n - 9)

    else
        n
'''
two('pap1', 'Oth starts to use Lib.add n as well. Its declared type fixes the instance.', LIBF, 'Mid.run (Lib.add n) n 0', 'Lib.inc n', 'Lib.add (n + 1) n', RUN)
two('pap2', 'Oth starts to use Lib.fst3 with a String. The declared type (a -> Int -> Int) does not fix the instance.', LIBF, 'Mid.run (Lib.fst3 n) n 0', 'Lib.inc n', 'Lib.fst3 "x" n', RUN)
LIBG = LIBF.replace('(add, fst3, inc)', '(add, inc, sub)') + '''

sub : Int -> Int -> Int
sub a b =
    if a > 50 then
        sub (a - 9) b

    else
        a * 3 - b


pick : Int -> (Int -> Int -> Int) -> Int -> Int
pick n f m =
    if n > 50 then
        pick (n - 9) f m

    else
        f n m
'''.replace('(add, inc, sub)', '(add, inc, sub)')
LIBG = LIBG.replace('(add, inc, sub)', '(add, inc, pick, sub)')
two('pap3', 'Oth starts to choose between Lib.add and Lib.sub, which gives Lib.add a second instance with the same parameters.', LIBG, 'Mid.run (Lib.add n) n 0', 'Lib.pick n Lib.sub n', 'Lib.pick n (if n > 7 then Lib.add else Lib.sub) n', RUN)
two('pap4', 'Oth starts to choose between Lib.add and Lib.sub, which gives Lib.sub a second instance with the same parameters.', LIBG, 'Mid.run (Lib.sub n) n 0', 'Lib.pick n Lib.add n', 'Lib.pick n (if n > 7 then Lib.add else Lib.sub) n', RUN)
