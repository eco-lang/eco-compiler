module FusionGlobalMapFnTest exposing (main)

{-| An elm/bytes encoder built by mapping a named top-level function over a list, after a 32-bit
length prefix, produces a buffer of the expected width.

`encodeByte` is a top-level function wrapping `Bytes.Encode.unsignedInt8`, used
with `List.map` rather than an inline lambda. The list `[ 7, 8, 9 ]` is encoded
as a big-endian `unsignedInt32` length followed by one byte per item, so the
encoded bytes are `[ 0, 0, 0, 3, 7, 8, 9 ]` and `Bytes.width` is 7. Only the
width is checked.

## eco

Such a list can be written by a fused loop, but only when the compiler knows what the mapped
function does. For a named function, `reifyMapBody` in
`compiler/src/Compiler/GenerateMlir/BytesFusion/Reify.elm` looks up its body. If that failed, the
ordinary encoder would give the same width, so the CHECK-MLIR lines assert that there is a loop
(`scf.while`) and a fused write.

The header is `unsignedInt32 BE (List.length xs)`, over the same `xs` as the `List.map`, because
that is the length-prefixed shape that `reifyLengthPrefixedLoop` recognises. In elm/bytes
`unsignedInt8` is only another name for the constructor `U8`, so inlining can leave `U8 n` as the
body of `encodeByte`, and that must be recognised too.

-}

-- CHECK: FusionGlobalMapFnTest: 7
-- CHECK-MODE: optimized
-- CHECK-MLIR: scf.while
-- CHECK-MLIR: eco.span.write %

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Encode as E
import Html exposing (text)


{-| Encodes one list item as an unsigned byte. It is a named function on purpose.
-}
encodeByte : Int -> E.Encoder
encodeByte n =
    E.unsignedInt8 n


main =
    let
        xs =
            [ 7, 8, 9 ]

        bytes =
            E.encode
                (E.sequence
                    (E.unsignedInt32 BE (List.length xs)
                        :: List.map encodeByte xs
                    )
                )

        result =
            Bytes.width bytes

        _ =
            Debug.log "FusionGlobalMapFnTest" result
    in
    text (String.fromInt result)
