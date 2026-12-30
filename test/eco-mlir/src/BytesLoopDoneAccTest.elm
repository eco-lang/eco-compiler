module BytesLoopDoneAccTest exposing (main)

{-| A count-based `Bytes.Decode.loop` whose `Done` returns the accumulator unchanged gives the items
in reverse read order.

The loop reads three unsigned bytes, `1 2 3`, consing each onto the accumulator, so `Done acc`
yields `[3,2,1]`. `BytesLoopDoneReverseTest` and `BytesLoopDoneLengthTest` run the same loop with
`Done (List.reverse acc)` and `Done (List.length acc)`.

## eco

`Bytes.Decode.loop` is fused into a fixed loop that builds a list, which is right only for the forms
that `reifyLoop` in `compiler/src/Compiler/GenerateMlir/BytesFusion/Reify.elm` recognises. It must
look at the `Done` result as well as at the item decoder: a fusion that ignored it would give the
same list for `Done acc`, `Done (List.reverse acc)` and `Done (List.length acc)`.

This form is fused, and the CHECK-MLIR line asserts that the fused read is there.

-}

-- CHECK: BytesLoopDoneAccTest: "[3,2,1]"
-- CHECK-MLIR: eco.span.read %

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
            Debug.log "BytesLoopDoneAccTest" output
    in
    text output
