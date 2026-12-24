module BytesLoopFusionGcStressTest exposing (main)

{-| A thousand 8,000-byte buffers, each encoded from a fresh list and decoded with a count-based
`Bytes.Decode.loop`, all decode back to the lists they were encoded from.

For each `k` from 0 to 999, `itemsFor k` gives 8,000 items, which are encoded
with `Bytes.Encode.sequence` and decoded by a loop that reads 8,000 unsigned
bytes and ends with `Done (List.reverse acc)`, so the list comes out in read
order. The program allocates a good deal per buffer, in the item list, the
encoder and the decoded list.

The output counts buffers whose decoded list differs from the original, or that
fail to decode, and the total number of items decoded. The test expects
`mismatches=0` and `8000000` items.

## eco

The decode loop is fused, which the CHECK-MLIR lines assert, and runs in a program that keeps the
native garbage collector busy. An 8,000-byte buffer is just below the 8 KiB large-object threshold,
so it is allocated in the nursery, where a minor collection can move it. A stale pointer into a
moved buffer, or a decoded list built wrongly around a collection, would show up as mismatches.
The number of buffers is chosen so that the program allocates several times the default size of the
nursery, and collections run between and around the decodes.

Among what is not tested: a collection while the loop's read cursor is live. The loop does not
allocate on the Elm heap, because `runtime/src/codegen/Passes/EcoListTemplate.cpp` turns its conses
into pushes onto a scratch stack and builds the list after the loop.
`test/eco-mlir/src/BytesFusedEncodeCursorSurvivesGCTest.elm` covers a live encoder cursor, and
`test/span-codegen/span_cursor_survives_minor_gc.mlir` live decoder cursors.

-}

-- CHECK: BytesLoopFusionGcStressTest: "mismatches=0 total=8000000"
-- CHECK-MLIR: eco.span.cursor %{{.*}}!eco.span.cursor<bytes, u8>
-- CHECK-MLIR: eco.span.read %

import Bytes exposing (Bytes)
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


{-| Returns 8,000 numbers from 0 to 255, in a sequence that depends on `k`.
-}
itemsFor : Int -> List Int
itemsFor k =
    List.map (\i -> modBy 256 (i * 7 + k)) (List.range 0 7999)


{-| Decodes 8,000 unsigned bytes into a list in read order, with the loop under test.
-}
decodeAll : Bytes -> Maybe (List Int)
decodeAll bytes =
    D.decode
        (D.loop ( 8000, [] )
            (\( n, acc ) ->
                if n <= 0 then
                    D.succeed (D.Done (List.reverse acc))

                else
                    D.map (\x -> D.Loop ( n - 1, x :: acc )) D.unsignedInt8
            )
        )
        bytes


main =
    let
        check k ( mismatches, total ) =
            let
                expected =
                    itemsFor k

                bytes =
                    E.encode (E.sequence (List.map E.unsignedInt8 expected))
            in
            case decodeAll bytes of
                Just decoded ->
                    if decoded == expected then
                        ( mismatches, total + List.length decoded )

                    else
                        ( mismatches + 1, total + List.length decoded )

                Nothing ->
                    ( mismatches + 1, total )

        ( bad, count ) =
            List.foldl check ( 0, 0 ) (List.range 0 999)

        output =
            "mismatches=" ++ String.fromInt bad ++ " total=" ++ String.fromInt count

        _ =
            Debug.log "BytesLoopFusionGcStressTest" output
    in
    text output
