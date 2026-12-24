module BytesLoopDoneLengthTest exposing (main)

{-| A count-based `Bytes.Decode.loop` whose `Done` returns the length of the accumulated list gives
that `Int`, not the list.

The loop reads three unsigned bytes, `1 2 3`, consing each onto the
accumulator, and `Done (List.length acc)` yields `3`. `BytesLoopDoneAccTest` and
`BytesLoopDoneReverseTest` run the same loop with `Done acc` and `Done (List.reverse acc)`.

## eco

`Bytes.Decode.loop` is fused into a fixed loop that builds a list, which is right only for the forms
that `reifyLoop` in `compiler/src/Compiler/GenerateMlir/BytesFusion/Reify.elm` recognises. It must
look at the `Done` result as well as at the item decoder: a fusion that ignored it would give the
same list for `Done acc`, `Done (List.reverse acc)` and `Done (List.length acc)`.

This form is not fused, and the CHECK-MLIR-NOT line asserts that there is no fused read.

-}

-- CHECK: BytesLoopDoneLengthTest: "3"
-- CHECK-MLIR-NOT: eco.span.read %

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
                                D.succeed (D.Done (List.length acc))

                            else
                                D.map (\x -> D.Loop ( n - 1, x :: acc )) D.unsignedInt8
                        )
                    )
                    bytes
            of
                Just v ->
                    String.fromInt v

                Nothing ->
                    "Nothing"

        _ =
            Debug.log "BytesLoopDoneLengthTest" output
    in
    text output
