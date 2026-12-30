module BytesDecodeInlinedFusionTest exposing (main)

{-| Decoders built from `Bytes.Decode` functions are fused into direct reads of the buffer, although
the inliner has already replaced those functions by their bodies. A decoder whose inlined form was
not recognised would still give the right result, but through the slower kernel path.

The CHECK-MLIR lines assert that a big-endian `u16`, a little-endian `f32`, an extraction of bytes
and a UTF-8 decode appear as fused operations. The other CHECK lines give the results.

Two of the decoders are special. `lengthOf` maps a kernel function whose Int result is raw,
`String.length`, over a fused read; that result must not be stored as a pointer. `computed` takes
its length from an expression of the `andThen` parameter, which fusion does not support, so it is
not fused, and only its result is checked.

-}

-- CHECK: u16be: Just 513
-- CHECK: f32le: Just 1.5
-- CHECK: mapped: Just 1026
-- CHECK: lpBytes: Just [7,9]
-- CHECK: lpString: Just "hi"
-- CHECK: lpShort: Nothing
-- CHECK: computed: Just [7]
-- CHECK: lengthOf: Just 2
-- CHECK-MLIR: eco.span.read_scalar {{.*}} u16(be)
-- CHECK-MLIR: eco.span.read_scalar {{.*}} f32(le)
-- CHECK-MLIR: eco.span.extract %{{.*}}!eco.span.cursor<bytes, u8>
-- CHECK-MLIR: eco.string.utf8_decode

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


{-| Returns the bytes `xs`, one for each Int.
-}
u8s : List Int -> Bytes
u8s xs =
    E.encode (E.sequence (List.map E.unsignedInt8 xs))


{-| Reads a big-endian unsigned 16-bit Int.
-}
u16be : Bytes -> Maybe Int
u16be bytes =
    D.decode (D.unsignedInt16 BE) bytes


{-| Reads a little-endian 32-bit Float.
-}
f32le : Bytes -> Maybe Float
f32le bytes =
    D.decode (D.float32 LE) bytes


{-| Reads a big-endian unsigned 16-bit Int and doubles it with `map`.
-}
mapped : Bytes -> Maybe Int
mapped bytes =
    D.decode (D.map (\x -> x * 2) (D.unsignedInt16 BE)) bytes


{-| Reads a one-byte length and then that many bytes.
-}
lpBytes : Bytes -> Maybe Bytes
lpBytes bytes =
    D.decode (D.unsignedInt8 |> D.andThen (\n -> D.bytes n)) bytes


{-| Reads a one-byte length and then a String of that many bytes.
-}
lpString : Bytes -> Maybe String
lpString bytes =
    D.decode (D.unsignedInt8 |> D.andThen (\n -> D.string n)) bytes


{-| Reads a one-byte length and then one byte fewer than it says.
-}
computed : Bytes -> Maybe Bytes
computed bytes =
    D.decode (D.unsignedInt8 |> D.andThen (\n -> D.bytes (n - 1))) bytes


{-| Returns the length of the String in the first two bytes.
-}
lengthOf : Bytes -> Maybe Int
lengthOf bytes =
    D.decode (D.map String.length (D.string 2)) bytes


{-| Returns the bytes of `b` as Ints, for logging.
-}
bytesToList : Bytes -> List Int
bytesToList b =
    D.decode (D.loop ( Bytes.width b, [] ) step) b |> Maybe.withDefault []


{-| Reads one byte onto the accumulator, or ends with it reversed when `k` bytes have been read.
-}
step : ( Int, List Int ) -> D.Decoder (D.Step ( Int, List Int ) (List Int))
step ( k, acc ) =
    if k <= 0 then
        D.succeed (D.Done (List.reverse acc))

    else
        D.map (\x -> D.Loop ( k - 1, x :: acc )) D.unsignedInt8


main =
    let
        _ =
            Debug.log "u16be" (u16be (u8s [ 2, 1 ]))

        _ =
            Debug.log "f32le" (f32le (E.encode (E.float32 LE 1.5)))

        _ =
            Debug.log "mapped" (mapped (u8s [ 2, 1 ]))

        _ =
            Debug.log "lpBytes" (lpBytes (u8s [ 2, 7, 9, 11 ]) |> Maybe.map bytesToList)

        _ =
            Debug.log "lpString" (lpString (u8s [ 2, 104, 105 ]))

        _ =
            Debug.log "lpShort" (lpBytes (u8s [ 5, 1, 2 ]) |> Maybe.map bytesToList)

        _ =
            Debug.log "computed" (computed (u8s [ 2, 7, 9 ]) |> Maybe.map bytesToList)

        _ =
            Debug.log "lengthOf" (lengthOf (u8s [ 104, 105 ]))
    in
    text "done"
