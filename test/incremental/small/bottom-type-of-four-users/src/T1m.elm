module T1m exposing (..)

import T0m exposing (..)


type T1 = W1 { q : T0 }


mk1 : Int -> T1
mk1 n =
    W1 { q = mk0 n }
