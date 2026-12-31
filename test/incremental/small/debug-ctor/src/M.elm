module M exposing (..)

import L


type T
    = P Int
    | Q String


name : T -> String
name =
    L.show << L.tell "t"


bad : Int -> Int
bad n =
    if n > 100 then
        Debug.todo "big"

    else
        L.twice (\x -> x + n) n
