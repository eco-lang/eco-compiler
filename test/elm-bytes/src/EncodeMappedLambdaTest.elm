module EncodeMappedLambdaTest exposing (main)

{-| A fused `Bytes.Encode.sequence (List.map f xs)` whose item function `f` is a lambda written at
the call, without a capture (`encodeTriples`) and with one (`encodeScaled`).

## eco

Fusion compiles the lambda's body inside the loop and never generates the closure, but the
`List.map` specialization the monomorphizer made for it is still emitted and names the lambda as its
callee, so the backend reported "references undefined fast evaluator" (PR #54 part 1;
plans/fused-encoder-item-bindings.md).

-}

-- CHECK: triples: [3,6,9]
-- CHECK: scaled: [5,10,15]

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


encodeTriples : List Int -> Bytes
encodeTriples xs =
    E.encode (E.sequence (List.map (\x -> E.unsignedInt8 (x * 3)) xs))


encodeScaled : Int -> List Int -> Bytes
encodeScaled k xs =
    E.encode (E.sequence (List.map (\x -> E.unsignedInt16 BE (x * k)) xs))


{-| `n` values, each read by `item`.
-}
decodeN : Int -> D.Decoder Int -> Bytes -> List Int
decodeN n item bytes =
    let
        step ( left, acc ) =
            if left == 0 then
                D.succeed (D.Done (List.reverse acc))

            else
                D.map (\v -> D.Loop ( left - 1, v :: acc )) item
    in
    D.decode (D.loop ( n, [] ) step) bytes
        |> Maybe.withDefault []


main =
    let
        _ =
            Debug.log "triples" (decodeN 3 D.unsignedInt8 (encodeTriples [ 1, 2, 3 ]))

        _ =
            Debug.log "scaled" (decodeN 3 (D.unsignedInt16 BE) (encodeScaled 5 [ 1, 2, 3 ]))
    in
    text ""
