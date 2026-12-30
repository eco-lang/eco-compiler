import sys
sys.path.insert(0,'/tmp/rel')
from h import main
CASES={}
K='module K exposing (..)\n\n\ntype Box\n    = Wrap (Int -> Int)\n    | Nope\n\n\nrun : Int -> Box -> Int\nrun x box =\n    case box of\n        Wrap f ->\n            f x\n\n        Nope ->\n            x\n\n\npick : (( Int, Int ) -> Bool) -> ( Int, Int ) -> Int\npick p q =\n    if p q then\n        Tuple.first q\n\n    else\n        Tuple.second q\n\n\nhold : (Int -> Int) -> Int -> Int\nhold f x =\n    if x > 100 then\n        f x\n\n    else\n        hold f (x + 50)\n'
A=main(['B','C'],'''
results : Int -> List String
results n =
    List.map String.fromInt (B.b n [ n, 2 ] ++ C.c n [ 1, n ])
''')
Bc='module B exposing (b)\n\nimport K exposing (Box(..))\n\n\nb : Int -> List Int -> List Int\nb n xs =\n    List.map (K.run n) (Maybe.withDefault [] (Maybe.map (\\w -> [ w, Nope ]) (Maybe.map Wrap (choose n)))) ++ xs\n\n\nchoose : Int -> Maybe (Int -> Int)\nchoose n =\n    if n > 3 then\n        Just (\\x -> x + n)\n\n    else if n > 1 then\n        Just (\\x -> x - n)\n\n    else\n        Nothing\n'
C0='module C exposing (c)\n\nimport K exposing (Box(..))\n\n\nc : Int -> List Int -> List Int\nc n xs =\n    List.map (\\x -> x + n) xs\n'
C1=C0.replace('List.map (\\x -> x + n) xs','List.map (K.run n) [ Wrap (\\x -> x + n), Wrap (List.foldl (+) n << List.repeat 2) ] ++ xs')
CASES['ambctor']=dict(what='B maps K.Wrap over a Maybe; unrelated C begins to build K.Wrap with its own lambdas',mods={'A':A,'B':Bc,'C':C0,'K':K},edit=[('C',C0,C1)])
Bf='module B exposing (b)\n\nimport K\n\n\nb : Int -> List Int -> List Int\nb n xs =\n    List.map (go (choose n)) xs\n\n\ngo : List (Int -> Int) -> Int -> Int\ngo fs x =\n    List.sum (List.map2 K.hold fs [ x, x + 1 ])\n\n\nchoose : Int -> List (Int -> Int)\nchoose n =\n    if n > 3 then\n        [ \\x -> x + n ]\n\n    else\n        [ \\x -> x - n, \\x -> x ]\n'
C2=C0.replace('import K exposing (Box(..))','import K').replace('Box(..)','')
CASES['ambfun']=dict(what='B passes K.hold on with a set of lambdas; unrelated C begins to call K.hold with its own lambda',mods={'A':A,'B':Bf,'C':C2,'K':K},edit=[('C',C2,C2.replace('List.map (\\x -> x + n) xs','List.map (K.hold (\\x -> x * n)) xs'))])
