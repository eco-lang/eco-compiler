module JsonValueEqualityDivergenceTest exposing (main)

{-| Natively `==` on two `Json.Encode.Value`s asks whether they are the same JSON. That is an
equivalence relation, and the hash of a Value agrees with it. Elm's `_Utils_eqHelp` compares two
JavaScript objects by the keys of the left one only, so for Values of different shapes its answer
can be `True` and can depend on the order of the operands.

The CHECK lines are the native answers, and the comment above each row gives JavaScript's. The last
three rows are about numbers. Natively NaN is not a Value, so `Encode.float (0 / 0)` is null, and an
Int beyond 2^53 keeps its 64 bits.

-}

-- DIVERGENCE: JS compares Values one-sidedly and keeps NaN and 53-bit Ints; native == on Values is JSON instance equality
-- CHECK: shorter list: False
-- CHECK: longer list: False
-- CHECK: object subset: False
-- CHECK: empty list vs number: False
-- CHECK: empty object vs string: False
-- CHECK: list vs string: False
-- CHECK: index object vs list: False
-- CHECK: nan vs null: True
-- CHECK: decode nan: Nothing
-- CHECK: 2^53+1 vs 2^53: False

import Html exposing (text)
import Json.Decode as D
import Json.Encode as E


main =
    let
        -- JS: True
        _ =
            Debug.log "shorter list" (E.list E.int [ 1 ] == E.list E.int [ 1, 2 ])

        -- JS: False
        _ =
            Debug.log "longer list" (E.list E.int [ 1, 2 ] == E.list E.int [ 1 ])

        -- JS: True
        _ =
            Debug.log "object subset" (E.object [ ( "a", E.int 1 ) ] == E.object [ ( "a", E.int 1 ), ( "b", E.int 2 ) ])

        -- JS: True
        _ =
            Debug.log "empty list vs number" (E.list E.int [] == E.int 5)

        -- JS: True
        _ =
            Debug.log "empty object vs string" (E.object [] == E.string "x")

        -- JS: True
        _ =
            Debug.log "list vs string" (E.list E.string [ "a", "b" ] == E.string "ab")

        -- JS: True
        _ =
            Debug.log "index object vs list" (E.object [ ( "0", E.int 1 ) ] == E.list E.int [ 1 ])

        -- JS: False (NaN is a Value under JS)
        _ =
            Debug.log "nan vs null" (E.float (0 / 0) == E.null)

        -- JS: Just NaN
        _ =
            Debug.log "decode nan" (D.decodeValue D.float (E.float (0 / 0)) |> Result.toMaybe)

        -- JS: True (both are the double 2^53)
        _ =
            Debug.log "2^53+1 vs 2^53" (E.int (2 ^ 53 + 1) == E.float (2 ^ 53))
    in
    text "done"
