module PairOfParametersTakenApartTest exposing (main)

{-| `f` puts its two parameters in a pair and takes it apart. One is a `number` by its use. The other has a type
variable as its type, is given a number by the call of `f`, and is passed to `g`, which does not say what it is. The call
returns 5.


## eco

The pair is made of numbers, so its parts are translated once for each type they are used at
(`specializeNumberDestruct` in compiler/src/Compiler/Monomorphize/Solver/Translate.elm). At `g q` the type
of `q` was taken for one that `q` has to itself, though it is that of `f`'s parameter, and was unknown. The
compiler stopped, in both build modes, with one value in two forms, `( Int, Int )` and `( Int, a )` (MONO\_052, MONO\_058).

-}

-- CHECK: a: 5

import Html


t : Int -> Int
t v =
    let
        f x o =
            let
                ( p, q ) =
                    ( x, o )

                g w =
                    2
            in
            g q + x
    in
    f 3 1


main : Html.Html msg
main =
    let
        _ =
            Debug.log "a" (t 5)
    in
    Html.text ""
