module UnusedComponentOfTypeVariableTest exposing (main)

{-| The first component of a tuple is not used. Its value is what a lambda returns, and has the type variable of the local function
`f` as its type. The call returns 1.

## eco

`f` is only used at a `number` that nothing decides, which becomes an `Int`. Inside `f` the tuple is translated on its own, where
the variable was of an unknown type (`knownVariables` in compiler/src/Compiler/Monomorphize/Solver/Translate.elm), so the
optimized program boxed the `Int`, which the runtime of the tests stops at (REP\_BOX\_002, MONO\_058).

-}

-- CHECK: t: 1

import Html


t : Int -> Int
t v =
    let
        f x =
            let
                ( p, q ) =
                    ( (\g -> x) v, "s" )
            in
            String.length q
    in
    f 1


main : Html.Html msg
main =
    let
        _ =
            Debug.log "t" (t 2)
    in
    Html.text ""
