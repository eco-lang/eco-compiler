module BytesFormsInlineTest exposing (main)

{-| The native runtime stores a `Bytes` value in several forms, and compiled code that decodes one
finds its first byte by a rule that depends on the form (`expandByteBufferAccessors` in
runtime/src/codegen/EcoBackend.cpp). A wrong rule for one form could give wrong numbers for that
form and leave the others right.

The forms decoded here are the empty `Bytes`, which is a constant; a small buffer; a large one, of
more than the 8 KiB above which an object is stored apart; a slice of each buffer, which refers to
the buffer's bytes instead of copying them; and a slice of a slice. `Bytes.Decode.bytes` makes a
slice when it takes 32 bytes or more.

Each line gives the width, the sum of the bytes, and the first four bytes as a big-endian integer.
The empty `Bytes` has no first four, so there the last is `Nothing`. In the program eco compiles,
the first four bytes are read by compiled code, and the sum by the runtime's own decoder, so it is
the first four that test the rule.

-}

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Html


-- CHECK: empty: (0,Just 0,Nothing)
-- CHECK: small: (100,Just 4950,Just 66051)
-- CHECK: sliceSmall: (40,Just 1180,Just 168496141)
-- CHECK: large: (20000,Just 2546416,Just 66051)
-- CHECK: sliceLarge: (5000,Just 642940,Just 1684366951)
-- CHECK: sliceSlice: (3000,Just 386604,Just 1802268014)


{-| Returns the sum of the bytes, read one at a time by a decoder loop.
-}
sumBytes : Bytes -> Maybe Int
sumBytes bs =
    D.decode
        (D.loop ( Bytes.width bs, 0 )
            (\( n, acc ) ->
                if n <= 0 then
                    D.succeed (D.Done acc)

                else
                    D.map (\b -> D.Loop ( n - 1, acc + b )) D.unsignedInt8
            )
        )
        bs


{-| Returns the width, the sum of the bytes and the first four bytes as a big-endian integer.
-}
describe : Bytes -> ( Int, Maybe Int, Maybe Int )
describe bs =
    ( Bytes.width bs, sumBytes bs, D.decode (D.unsignedInt32 BE) bs )


{-| Creates `n` bytes that count up from 0 and start again after 255.
-}
bytesOf : Int -> Bytes
bytesOf n =
    E.encode (E.sequence (List.map (\i -> E.unsignedInt8 (modBy 256 i)) (List.range 0 (n - 1))))


{-| Returns the `len` bytes that follow the first `skip`, or the empty `Bytes` if there are too
few.
-}
sliceOf : Int -> Int -> Bytes -> Bytes
sliceOf skip len bs =
    D.decode (D.map2 (\_ b -> b) (D.bytes skip) (D.bytes len)) bs
        |> Maybe.withDefault (E.encode (E.sequence []))


main =
    let
        small =
            bytesOf 100

        large =
            bytesOf 20000

        sliceLarge =
            sliceOf 100 5000 large

        _ =
            Debug.log "empty" (describe (E.encode (E.sequence [])))

        _ =
            Debug.log "small" (describe small)

        _ =
            Debug.log "sliceSmall" (describe (sliceOf 10 40 small))

        _ =
            Debug.log "large" (describe large)

        _ =
            Debug.log "sliceLarge" (describe sliceLarge)

        _ =
            Debug.log "sliceSlice" (describe (sliceOf 7 3000 sliceLarge))
    in
    Html.text "done"
