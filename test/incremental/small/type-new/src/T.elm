module T exposing (Shape(..), size)


type Shape
    = Dot
    | Line Int


size : Shape -> Int
size s =
    case s of
        Dot ->
            0

        Line n ->
            n
