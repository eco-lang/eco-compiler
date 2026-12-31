module T exposing (Shape(..), area)


type Shape
    = Dot
    | Box Int
    | Line Int Int


area : Shape -> Int
area s =
    case s of
        Dot ->
            0

        Box n ->
            n * n

        Line a b ->
            a - b
