module Given exposing (Box(..), Shape(..), first, half, named, pair, swap, twice)


type Box a
    = Box a


type Shape a b
    = Dot a
    | Line a b
    | Corner a b a


twice : a -> List a
twice x =
    [ x, x ]


pair : a -> b -> ( a, b )
pair x y =
    ( x, y )


swap : ( a, b ) -> ( b, a )
swap ( x, y ) =
    ( y, x )


first : List a -> Maybe a
first xs =
    case xs of
        x :: _ ->
            Just x

        [] ->
            Nothing


half : Int -> Int
half n =
    n // 2


named : { r | name : String } -> String
named r =
    r.name
