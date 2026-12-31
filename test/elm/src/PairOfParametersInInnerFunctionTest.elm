module PairOfParametersInInnerFunctionTest exposing (main)

{-| As `PairOfParametersTakenApartTest`, with the pair in `h`, a function inside `f`. The call returns 5.


## eco

`h` is translated on its own, and is told that both parameters of `f` are numbers (MONO\_058). The pair was then handled as in that
test, with the same fault, in both build modes.

-}

-- CHECK: a: 5

import Html


t : Int -> Int
t v =
    let
        f x o =
            let
                h u =
                    let
                        ( p, q ) =
                            ( x, o )

                        g w =
                            2
                    in
                    g q + x
            in
            h "s"
    in
    f 3 1


main : Html.Html msg
main =
    let
        _ =
            Debug.log "a" (t 5)
    in
    Html.text ""
