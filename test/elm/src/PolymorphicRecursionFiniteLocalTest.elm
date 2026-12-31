module PolymorphicRecursionFiniteLocalTest exposing (main)

{-| Local functions that call each other at larger types, which comes to an end after four turns.

Each turn shifts four type variables on by one, as `PolymorphicRecursionFiniteChainTest` does with functions of a module.

-}

-- CHECK: local: 24

import Html exposing (text)


use : Int -> Int
use k =
    let
        ev : Int -> a1 -> a2 -> a3 -> a4 -> Int
        ev n a1 a2 a3 a4 =
            if n <= 0 then
                0

            else
                1 + od (n - 1) [ n ] [ a1 ] [ a2 ] [ a3 ]

        od : Int -> a1 -> a2 -> a3 -> a4 -> Int
        od n a1 a2 a3 a4 =
            if n <= 0 then
                0

            else
                1 + ev (n - 1) a1 a2 a3 a4
    in
    ev k 1 1 1 1 + od k 1 1 1 1


main =
    let
        _ =
            Debug.log "local" (use 12)
    in
    text "done"
