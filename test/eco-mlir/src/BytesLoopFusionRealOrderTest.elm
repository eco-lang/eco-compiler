module BytesLoopFusionRealOrderTest exposing (main)

{-| A count-based `Bytes.Decode.loop`, with the initial state first and the step function second,
decodes three bytes into the accumulated list.

The step function uses `Bytes.Decode.map` to read one unsigned byte and cons it
onto the accumulator, and `Bytes.Decode.succeed` to finish with `Done acc`
after three reads. The input `1 2 3` therefore decodes to `[3,2,1]`.

## eco

Checks that `Bytes.Decode.loop` is fused when called with the argument order of elm/bytes,
`loop : state -> (state -> Decoder (Step state a)) -> Decoder a`. A recogniser that expected the
step function first would fuse no real loop, and the output would still be right, so the CHECK-MLIR
lines are what shows it: they assert a byte cursor, a fused read and a bounds check
(`eco.span.require`). The recogniser must also know `Bytes.Decode.map` and `Bytes.Decode.succeed` in
the form that inlining leaves them in inside the step function.

`BytesLoopDoneAccTest`, `BytesLoopDoneReverseTest` and `BytesLoopDoneLengthTest` check different
`Done` results.

-}

-- CHECK: BytesLoopFusionRealOrderTest: "[3,2,1]"
-- CHECK-MLIR: eco.span.cursor %{{.*}}!eco.span.cursor<bytes, u8>
-- CHECK-MLIR: eco.span.read %
-- CHECK-MLIR: eco.span.require

import Bytes exposing (Bytes)
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


main =
    let
        bytes =
            E.encode (E.sequence [ E.unsignedInt8 1, E.unsignedInt8 2, E.unsignedInt8 3 ])

        output =
            case
                D.decode
                    (D.loop ( 3, [] )
                        (\( n, acc ) ->
                            if n <= 0 then
                                D.succeed (D.Done acc)

                            else
                                D.map (\x -> D.Loop ( n - 1, x :: acc )) D.unsignedInt8
                        )
                    )
                    bytes
            of
                Just v ->
                    "[" ++ String.join "," (List.map String.fromInt v) ++ "]"

                Nothing ->
                    "Nothing"

        _ =
            Debug.log "BytesLoopFusionRealOrderTest" output
    in
    text output
