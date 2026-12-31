module T exposing (..)


type Box
    = Box String


mk : Int -> Box
mk n =
    Box (String.fromInt n)


un : Box -> String
un (Box s) =
    s
