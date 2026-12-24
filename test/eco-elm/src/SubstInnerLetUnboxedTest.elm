module SubstInnerLetUnboxedTest exposing (main)

{-| An inner `let` of an unannotated local function that is used at a type with
an unboxed field.

`swap`'s element type is one variable in its own type and, because every local
definition is given ids of its own, another in the type of `keyed`. The `subst`
monomorphization engine bound only the first, so `keyed` read the unboxed `Int`
of each pair as a pointer, and comparing two of them aborted.

The JIT harness compiles it with that engine; the other runners use the solver engine, which was right.

-}

-- CONFIG: { "mono": { "engine": "subst" } }
-- CHECK: sorted: [(1,"c"),(2,"b"),(3,"a")]
-- CHECK: sum: 6

import Html exposing (text)


rows : List ( Int, String )
rows =
    List.map (\i -> ( i, String.fromChar (Char.fromCode (100 - i)) )) [ 3, 1, 2 ]


sorted : List ( Int, String )
sorted =
    let
        order rs =
            let
                keyed =
                    List.map (\( idx, s ) -> ( ( idx, s ), idx )) rs
            in
            List.map Tuple.first (List.sortBy Tuple.second keyed)
    in
    order rows


main =
    let
        _ =
            Debug.log "sorted" sorted

        _ =
            Debug.log "sum" (List.sum (List.map Tuple.first sorted))
    in
    text "done"
