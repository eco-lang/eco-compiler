module LocalMutualRecursionGrowingTypeTest exposing (main)

{-| Two local functions that call each other with a type that grows, from `a` to `( a, a )`.

Each type needs a copy of the functions, and there is no last one. Without a limit the compiler would
make copies for ever. `PolymorphicRecursionThroughNestedListTest` is the same for functions of a module.

-}

-- DIVERGENCE: eco rejects polymorphic recursion (each function is specialised per type); Elm 0.19.1 compiles and runs it
-- COMPILE-ERROR: MONOMORPHIZATION ERROR, polymorphic recursion
-- CHECK: -- MONOMORPHIZATION ERROR -

import Html exposing (text)


grow : Int -> String
grow k =
    let
        ev : Int -> a -> Maybe a -> String
        ev n x m =
            if n <= 0 then
                case m of
                    Just _ ->
                        "j"

                    Nothing ->
                        "n"

            else
                od (n - 1) ( x, x ) (Just ( x, x ))

        od : Int -> a -> Maybe a -> String
        od n x m =
            if n <= 0 then
                "o"

            else
                ev (n - 2) x Nothing
    in
    ev k ( k, "q" ) (Just ( k, "r" )) ++ od k 1 Nothing


main =
    let
        _ =
            Debug.log "grow" (grow 3)
    in
    text "done"
