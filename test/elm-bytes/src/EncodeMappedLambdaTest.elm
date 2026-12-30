module EncodeMappedLambdaTest exposing (main)

{-| A fused `Bytes.Encode.sequence (List.map f xs)` whose item function `f` is a lambda written at
the call, without a capture (`encodeTriples`) and with one (`encodeScaled`).

## eco

Fusion compiles the lambda's body inside the loop and does not generate the closure there, but the
`List.map` specialization the monomorphizer made for it is still emitted and names the lambda as its
callee. The lambda must therefore be defined all the same (`queueSkippedLambdas` in
compiler/src/Compiler/GenerateMlir/Expr.elm); otherwise the backend rejects the program with
"references undefined fast evaluator".

-}

-- CHECK: triples: [3,6,9]
-- CHECK: scaled: [5,10,15]

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


{-| Writes three times each number as a byte.
-}
encodeTriples : List Int -> Bytes
encodeTriples xs =
    E.encode (E.sequence (List.map (\x -> E.unsignedInt8 (x * 3)) xs))


{-| Writes `k` times each number as 16 bits; the lambda captures `k`.
-}
encodeScaled : Int -> List Int -> Bytes
encodeScaled k xs =
    E.encode (E.sequence (List.map (\x -> E.unsignedInt16 BE (x * k)) xs))


{-| Decodes `n` values, each read by `item`, or gives `[]` if the decode fails.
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
