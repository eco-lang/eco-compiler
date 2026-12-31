module B exposing (..)


type Inner
    = X
    | Y


type Outer
    = Outer Int (List Inner)


outer : Int -> Outer
outer n =
    Outer n []
