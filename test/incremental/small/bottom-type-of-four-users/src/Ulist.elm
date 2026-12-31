module Ulist exposing (..)

import T1m exposing (..)


u : Int -> List T1
u n =
    List.map mk (List.range 0 (modBy 4 n))


mk : Int -> T1
mk =
    mk1
