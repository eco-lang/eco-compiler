module LssGapKernelPipeline exposing (main)

{-| A JSON decoder that produces a partially applied constructor can be passed to another function
and finished there.

`decodePair` is `Json.Decode.map Pair` over field `"a"`, so it decodes to an `Int -> Pair`.
`consume` maps over that decoder to apply the function to 2, then decodes `{"a":7}`, giving
`Pair 7 2` and printing 9.

## eco

The program is a small case for lambda-set specialization, which tracks the functions that can
reach each call. Here the function is made inside `Json.Decode.map`, which is implemented outside
Elm, and is applied in another definition.

Building with `ECO_REPORT_LSS=1 ECO_REPORT_LSS_ARROW=1` prints, in the lines that start with
`pos|`, what the compiler knows about the function types in the types of compiled definitions. The
test does not check them.

-}

-- CHECK: kernelPipeline: 9

import Html exposing (text)
import Json.Decode as D


{-| Two Ints, the first decoded and the second supplied afterwards.
-}
type Pair
    = Pair Int Int


{-| Adds the two Ints of a `Pair`.
-}
pairValue : Pair -> Int
pairValue (Pair a b) =
    a + b


{-| A decoder for an object's field `a`, giving a `Pair` that still needs its second Int.
-}
decodePair : D.Decoder (Int -> Pair)
decodePair =
    D.map Pair (D.field "a" D.int)


{-| Decodes a fixed document with `dec`, applies the function to 2 and returns the pair's sum, or
0 when decoding fails. The `String` is ignored.
-}
consume : D.Decoder (Int -> Pair) -> String -> Int
consume dec _ =
    case D.decodeString (D.map (\f -> pairValue (f 2)) dec) "{\"a\":7}" of
        Ok n ->
            n

        Err _ ->
            0


main =
    let
        _ =
            Debug.log "kernelPipeline" (consume decodePair "unused")
    in
    text "hello"
