module RecordOfParametersInInnerFunctionTest exposing (main)

{-| As `PairOfParametersInInnerFunctionTest`, with a record and with a type of one constructor in place of the pair, and with a
`Float` for the first parameter in one of the calls. The calls return 5, 6 and 5.
-}

-- CHECK: a: (5,6,5)

import Html


type Both a b
    = Both a b


t : Int -> ( Int, Int, Int )
t v =
    let
        f x o =
            let
                h u =
                    let
                        { p, q } =
                            { p = x, q = o }

                        g i w =
                            2
                    in
                    g 2 q + x
            in
            h "s"

        k x o =
            let
                h u =
                    let
                        (Both p q) =
                            Both x o

                        g i w =
                            i
                    in
                    g x q * 2
            in
            h "s"
    in
    ( f 3 1, k 3 1, f 2.5 1 |> round )


main : Html.Html msg
main =
    let
        _ =
            Debug.log "a" (t 5)
    in
    Html.text ""
