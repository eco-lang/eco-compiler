module BytesEncodeRecordListFusionTest exposing (main)

{-| A length-prefixed list of records, encoded as
`Bytes.Encode.sequence (count :: List.map encodeRecord records)` with each record's fields at mixed
widths, encodes to the right bytes.

Each record is written as an unsigned 32-bit big-endian `id`, a little-endian
64-bit `value`, a signed 16-bit big-endian `delta` and an unsigned 8-bit `flag`,
15 bytes in all. Two records after the 4-byte count make 34 bytes.

The bytes are decoded field by field and must give back the count and both
records, including the extreme values `4294967295`, `32767` and `255`.

## eco

The encoder is fused into one loop over the list that writes each record's fields directly. The
fields written are numbers but the list's elements are not, so the loop must read each element as a
boxed value. Reading it as a raw number, from the type of the writes, gives `eco.project.record` an
operand that is not a record. The CHECK-MLIR line asserts that the encoder was fused, by the `f64`
write of `value`.

The read-back is field by field on purpose, and is meant not to be fused. No line asserts that it is
not.

-}

-- CHECK: width: 34
-- CHECK: decoded: "count 2: 7 1.5 -3 9; 4294967295 -0.25 32767 255"
-- CHECK-MODE: optimized
-- CHECK-MLIR: eco.span.write_scalar {{.*}} f64(

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


{-| One element of the encoded list. The fields are encoded at four different widths.
-}
type alias Record =
    { id : Int
    , value : Float
    , delta : Int
    , flag : Int
    }


{-| Encodes a record in 15 bytes, its fields in order.
-}
encodeRecord : Record -> E.Encoder
encodeRecord r =
    E.sequence
        [ E.unsignedInt32 BE r.id
        , E.float64 LE r.value
        , E.signedInt16 BE r.delta
        , E.unsignedInt8 r.flag
        ]


{-| Encodes the number of records in four bytes, followed by the records.
-}
encode : List Record -> Bytes
encode records =
    E.encode (E.sequence (E.unsignedInt32 BE (List.length records) :: List.map encodeRecord records))


{-| A decoder for what `encodeRecord` writes.
-}
recordDecoder : D.Decoder Record
recordDecoder =
    D.map4 Record (D.unsignedInt32 BE) (D.float64 LE) (D.signedInt16 BE) D.unsignedInt8


{-| Returns the four fields in order, separated by spaces.
-}
show : Record -> String
show r =
    String.fromInt r.id ++ " " ++ String.fromFloat r.value ++ " " ++ String.fromInt r.delta ++ " " ++ String.fromInt r.flag


main =
    let
        bytes =
            encode [ Record 7 1.5 -3 9, Record 4294967295 -0.25 32767 255 ]

        decoded =
            D.decode (D.map3 (\count a b -> "count " ++ String.fromInt count ++ ": " ++ show a ++ "; " ++ show b) (D.unsignedInt32 BE) recordDecoder recordDecoder) bytes

        _ =
            Debug.log "width" (Bytes.width bytes)

        _ =
            Debug.log "decoded" (Maybe.withDefault "failed" decoded)
    in
    text "done"
