module AllocGroupNoInlineSpanCastTest exposing (main)

{-| The native backend can lower a run of neighbouring allocations as one group. Another pass,
`SpanToLLVM`, can put a cast of one member's result between the members, and `lowerAllocGroups` in
runtime/src/codegen/Passes/EcoToLLVMHeap.cpp must accept that. If it took the members to be
adjacent, compiling this program would fail.

Groups like these are split up again when allocation is inlined, so the test needs inlining off,
which is how the JIT harness compiles a test that has a `BOXES` line.
`encodeWith` allocates its encoders as values; the endianness is a top-level constant for the
first and a parameter for the others. The checks are the widths of the two encodings, 14 bytes
each, and that no number is boxed; the bytes themselves are not checked.

-}

-- BOXES: 0
-- CHECK: width: "14"
-- CHECK: width-le: "14"

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Encode as E
import Html


{-| Encodes `x`, `x` again, 1.0 and `x + 1` in 14 bytes. The first is big-endian and the others
have the endianness `e`.
-}
encodeWith : Endianness -> Int -> Bytes
encodeWith e x =
    E.encode (E.sequence [ E.unsignedInt16 big x, E.unsignedInt16 e x, E.float64 e 1.0, E.unsignedInt16 e (x + 1) ])


{-| Big-endian, as a top-level constant rather than the constructor itself.
-}
big : Endianness
big =
    BE


main =
    let
        _ =
            Debug.log "width" (String.fromInt (Bytes.width (encodeWith BE 258)))

        _ =
            Debug.log "width-le" (String.fromInt (Bytes.width (encodeWith LE 7)))
    in
    Html.text "done"
