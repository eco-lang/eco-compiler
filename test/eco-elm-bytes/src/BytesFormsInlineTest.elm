module BytesFormsInlineTest exposing (main)

{-| A Bytes decoder reads its buffer's length and first byte inline (plans/native-perf-gaps-from-jvm-study.md
P5.1): `header.size` for every form, the bytes in the object for a plain buffer, the runtime call for a large
buffer or a slice. Each form is decoded here: the empty Bytes (an embedded constant), a small buffer, a large one
(over the 8 KiB large-object threshold), a slice of each (`Bytes.Decode.bytes` of 32 bytes or more), and a slice
of a slice. Each line is the width, the sum of the bytes (a count loop of unsignedInt8), and the first four bytes
as a big-endian unsignedInt32.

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


describe : Bytes -> ( Int, Maybe Int, Maybe Int )
describe bs =
    ( Bytes.width bs, sumBytes bs, D.decode (D.unsignedInt32 BE) bs )


bytesOf : Int -> Bytes
bytesOf n =
    E.encode (E.sequence (List.map (\i -> E.unsignedInt8 (modBy 256 i)) (List.range 0 (n - 1))))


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
