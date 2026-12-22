module UsersC exposing (run)

import Lib


useC1 : Int -> List Int
useC1 n =
    Lib.runAll (n + 20) [ 1, 2, n ] ++ [ Lib.sumAll (n + 20) [ 3, n ] ]


run : Int -> List Int
run n =
    useC1 n

