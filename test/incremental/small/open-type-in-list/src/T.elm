module T exposing (..)

type Opt a
    = Non
    | Som a


type Box a
    = Box (List a)


none : Opt a
none =
    Non


empty : Int -> Box a
empty n =
    if n > 100 then
        empty (n - 1)

    else
        Box []


size : Box a -> Int
size b =
    case b of
        Box xs ->
            List.length xs


isNon : Opt a -> Int
isNon o =
    case o of
        Non ->
            1

        _ ->
            2
