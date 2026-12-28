module SubstInnerLetUnboxedTest exposing (main)

{-| An inner `let` of a local function without a type annotation, where the function is used at a
type with an unboxed field.

The element type of `order` is one type variable in the type of `order` itself and another in the
type of the inner `keyed`. An engine that binds only the first reads the raw Int in each pair of
`keyed` as a pointer, and the program aborts when `List.sortBy` compares two of them.

The CHECK lines give the sorted list and the sum of its Ints. The substitution engine once had this
fault. The test ran it natively until 2026-12-28; since then native code is made with the solver
engine only (invariant MONO_053).

-}

-- CHECK: sorted: [(1,"c"),(2,"b"),(3,"a")]
-- CHECK: sum: 6

import Html exposing (text)


{-| Three pairs whose Ints are out of order: `(3,"a")`, `(1,"c")` and `(2,"b")`.
-}
rows : List ( Int, String )
rows =
    List.map (\i -> ( i, String.fromChar (Char.fromCode (100 - i)) )) [ 3, 1, 2 ]


{-| `rows` in order of their Ints, sorted by the unannotated local function under test.
-}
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
