module BytesFusedEncodeCursorSurvivesGCTest exposing (main)

{-| A length-prefixed list encoder whose per-item byte is computed by an allocation-heavy function
writes every byte correctly.

The encoder is `Bytes.Encode.sequence (count :: List.map encodeItem xs)` over
the 4,000 integers `0` to `3999`. Each item's byte is `heavy x`, which builds
and folds a 3,000-element list, so encoding the 4,004 bytes allocates a great
deal along the way.

The bytes after the 4-byte count are read back one at a time and compared with
`heavy` computed directly for each item; the test expects no mismatches and a
width of 4,004.

## eco

A fused encoder writes through a cursor, a pair of raw pointers into its buffer. `heavy` runs inside
the write loop, so a minor garbage collection can happen between two writes and move the buffer.
`runtime/src/codegen/Passes/SpanToLLVM.cpp` must then rebuild the cursor from the moved buffer. A
cursor left as it was would write into memory the buffer has left, and those bytes would be missing
from the result. The pass must also mark the buffer as still being filled, so that the concurrent
tenure job, which copies survivors to the old generation, does not copy it while it is written.

The number of items and the length of the list in `heavy` are chosen so that one encode allocates
several times the default size of the nursery. With much smaller ones the test could pass without a
collection during the encode. The read-back itself allocates little.

The CHECK-MLIR line asserts that the encoder was fused. Nothing asserts that a collection took
place.

-}

-- CHECK: BytesFusedEncodeCursorSurvivesGCTest: "mismatches=0 width=4004"
-- CHECK-MODE: optimized
-- CHECK-MLIR: eco.span.write %

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


{-| Returns a byte (0 to 255) computed from `x` by building and folding a
3,000-element list.
-}
heavy : Int -> Int
heavy x =
    List.range 0 2999
        |> List.map (\i -> i * x + 1)
        |> List.foldl (\v acc -> modBy 251 (acc * 31 + v)) x
        |> modBy 256


{-| The Ints to encode, 0 to 3999.
-}
items : List Int
items =
    List.range 0 3999


{-| Encodes `heavy x` as one byte.
-}
encodeItem : Int -> E.Encoder
encodeItem x =
    E.sequence [ E.unsignedInt8 (heavy x) ]


{-| Encodes the length of `xs` in four bytes, followed by one byte for each item.
-}
encodeAll : List Int -> Bytes
encodeAll xs =
    E.encode (E.sequence (E.unsignedInt32 BE (List.length xs) :: List.map encodeItem xs))


{-| Returns the byte at offset `k`, or -1 when `bytes` is too short.
-}
byteAt : Bytes -> Int -> Int
byteAt bytes k =
    case D.decode (D.map2 (\_ b -> b) (D.bytes k) D.unsignedInt8) bytes of
        Just b ->
            b

        Nothing ->
            -1


main =
    let
        bytes =
            encodeAll items

        expected =
            List.map heavy items

        mismatches =
            List.map2 (\k e -> if byteAt bytes (4 + k) == e then 0 else 1) items expected
                |> List.sum

        output =
            "mismatches=" ++ String.fromInt mismatches ++ " width=" ++ String.fromInt (Bytes.width bytes)

        _ =
            Debug.log "BytesFusedEncodeCursorSurvivesGCTest" output
    in
    text output
