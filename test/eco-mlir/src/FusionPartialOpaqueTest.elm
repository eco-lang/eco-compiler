module FusionPartialOpaqueTest exposing (main)

{-| An elm/bytes encoder that mixes fixed encoders with one produced by a function argument chosen
at runtime encodes all of its parts.

`encodeWith` sequences `unsignedInt8 7`, the encoder returned by its function
argument applied to `n`, and `string "hi"`. Called with `pickEnc 42` and 42, the
middle encoder writes the single byte 42, so the bytes are `[ 7, 42, 'h', 'i' ]`
and `Bytes.width` is 4. Only the width is checked.

## eco

An encoder whose shape is not known at compile time must not stop the parts around it from being
fused. `compiler/src/Compiler/GenerateMlir/BytesFusion/Reify.elm` makes it an `EOpaque` node, which
is written at run time by `eco.bytes.encoder_write`. The CHECK-MLIR lines assert that this op, a
fused buffer, a fused write and a UTF-8 write are all in the program.

`pickEnc` chooses between two encoders so that the compiler cannot tell which one it gets. Passing
`unsignedInt8` directly could let the whole encoder be fused, and the op under test would not
appear.

-}

-- CHECK: FusionPartialOpaqueTest: 4
-- CHECK-MODE: optimized
-- CHECK-MLIR: eco.span.alloc %{{.*}}!eco.span.cursor<bytes, u8>
-- CHECK-MLIR: eco.bytes.encoder_write
-- CHECK-MLIR: eco.span.write %
-- CHECK-MLIR: eco.string.utf8_encode

import Bytes exposing (Bytes)
import Bytes.Encode as E
import Html exposing (text)


{-| Encodes 7, the encoder that `mkEnc` returns for `n`, and the text `hi`, in that order.
-}
encodeWith : (Int -> E.Encoder) -> Int -> Bytes
encodeWith mkEnc n =
    E.encode
        (E.sequence
            [ E.unsignedInt8 7
            , mkEnc n
            , E.string "hi"
            ]
        )


{-| Returns one of two encoders depending on whether `n` is even, so which encoder
`encodeWith` receives is decided at runtime. Both write their argument as one
unsigned byte.
-}
pickEnc : Int -> (Int -> E.Encoder)
pickEnc n =
    if modBy 2 n == 0 then
        E.unsignedInt8

    else
        \v -> E.unsignedInt8 (v + 0)


main =
    let
        bytes =
            encodeWith (pickEnc 42) 42

        result =
            Bytes.width bytes

        _ =
            Debug.log "FusionPartialOpaqueTest" result
    in
    text (String.fromInt result)
