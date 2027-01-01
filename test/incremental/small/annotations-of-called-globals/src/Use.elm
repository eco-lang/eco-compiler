module Use exposing (all)

import Apply
import Given exposing (Box(..), Shape(..))


all : Int -> String
all n =
    String.join ","
        [ String.fromInt (List.sum (Apply.one Given.twice n))
        , box (Apply.one Box (n + 1))
        , both (Apply.two Given.pair n "p")
        , shape (Apply.two Line n "q")
        , shape (Apply.three Corner ( n, "r", 3 ))
        , String.join "-" (List.map both (Apply.within Given.swap [ ( "s", n ) ] |> List.map Given.swap |> List.map Given.swap))
        , String.fromInt (Apply.keep Given.first 0 [ n, 2 ])
        , String.fromInt (Apply.one Given.half n)
        , Apply.one Given.named { name = "t", size = n }
        ]


box : Box Int -> String
box (Box n) =
    String.fromInt n


both : ( Int, String ) -> String
both ( n, s ) =
    s ++ String.fromInt n


shape : Shape Int String -> String
shape s =
    case s of
        Dot n ->
            String.fromInt n

        Line n t ->
            t ++ String.fromInt n

        Corner n t m ->
            t ++ String.fromInt (n + m)
