module IntCaseLargeLiteralTest exposing (main)

{-| A `case` on an Int with a pattern at or above 2^32 matches only that exact value, not a value
that agrees with it in the low 32 bits.

`classify` has the patterns `5000000000` and `7`. The scrutinee 705032704 is 5000000000 - 2^32, so
it agrees with 5000000000 in its low 32 bits; it must fall through to the wildcard and give
`"other"`.

In native code the pattern must keep its 64 bits in the MLIR that the compiler writes and in its
lowering. `EcoControlFlowToSCF.cpp` therefore lowers an Int `case` like this one, with a pattern
above 2^31 - 1, to a chain of comparisons: `scf.index_switch` would cut the scrutinee down to 32
bits.

-}

-- CHECK: big: "big"
-- CHECK: low: "other"
-- CHECK: seven: "seven"

import Html exposing (text)


{-| Names the two Ints that have a pattern, and returns `"other"` for the rest.
-}
classify : Int -> String
classify n =
    case n of
        5000000000 ->
            "big"

        7 ->
            "seven"

        _ ->
            "other"


main =
    let
        _ =
            Debug.log "big" (classify 5000000000)

        _ =
            Debug.log "low" (classify 705032704)

        _ =
            Debug.log "seven" (classify 7)
    in
    text "done"
