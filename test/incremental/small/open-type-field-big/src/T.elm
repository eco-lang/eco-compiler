module T exposing (..)

type Id a
    = Id Int


un : Id a -> Int
un (Id n) =
    n
