module UnusedFloatInTupleOfTypeVariableTest exposing (main)

{-| `n` has a type variable as its type in the local function `f`, and is in a tuple with a `Float` in a function inside `f`. The
tuple is taken apart and neither part is used. The call returns 3.

## eco

As `UnusedComponentOfTypeVariableTest`: `n` is a `number` that becomes an `Int`, and the inner function `h` saw a type variable
instead. The compiler stopped, in both build modes, with one value in two forms, `Int` and `a` (MONO\_052, MONO\_058).

-}

-- CHECK: a: 3

import Html


ap : (Int -> Int) -> Int -> Int
ap k_ y_ =
    k_ y_ + 1


t : Int -> Int
t v =
    let
        f n g =
            let
                h u =
                    case ( n, 2.5 ) of
                        ( p, q ) ->
                            u
            in
            h g
    in
    f 2 v


main : Html.Html msg
main =
    let
        _ =
            Debug.log "a" (t 3)
    in
    Html.text ""
