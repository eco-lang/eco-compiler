module UsersB exposing (run)

import Lib


useB1 : Int -> List Int
useB1 n =
    Lib.runAll (n + 10) [ 1, 2, n ] ++ [ Lib.sumAll (n + 10) [ 3, n ] ]


useB2 : Int -> List Int
useB2 n =
    Lib.runAll (n + 11) [ 1, 2, n ] ++ [ Lib.sumAll (n + 11) [ 3, n ] ]


run : Int -> List Int
run n =
    useB1 n ++ useB2 n

