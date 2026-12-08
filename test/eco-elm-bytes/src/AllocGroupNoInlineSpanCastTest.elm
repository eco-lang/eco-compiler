module AllocGroupNoInlineSpanCastTest exposing (main)

{-| Bytes encoders whose endianness is a constant or a parameter, lowered without
inline allocation (plans/primitive-boxing-elimination.md, found by the corpus box
census).

`-- BOXES:` runs the JIT child with `ECO_INLINE_ALLOC=0`, so the encoders'
constructor allocations keep their allocation groups. SpanToLLVM put an
`unrealized_conversion_cast` of a group leader's result between it and the next
member, and `lowerAllocGroups` asserted ("expected group member after leader").
The group is now cut there, or the cast is left in place when it only reads a
member's result. The program encodes, so the lowered code also runs.

-}

-- BOXES: 0
-- CHECK: width: "14"
-- CHECK: width-le: "14"

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Encode as E
import Html


encodeWith : Endianness -> Int -> Bytes
encodeWith e x =
    E.encode (E.sequence [ E.unsignedInt16 big x, E.unsignedInt16 e x, E.float64 e 1.0, E.unsignedInt16 e (x + 1) ])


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
