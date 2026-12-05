module BytesDecodeInlinedFusionTest exposing (main)

{-| Decoders that reach bytes fusion already inlined fuse. The inliner's whitelist holds the
`Bytes.Decode` functions, so `unsignedInt16 BE` arrives as `Decoder (read_u16 (BE == LE))`,
`bytes n` as `Decoder (read_bytes n)`, and `andThen` / `map` as the `Decoder` constructor around
their closures. `Reify.reifyKernelRead` and `Reify.reifyInlinedCombinator` read those forms; before
them only the argument-free primitives (`unsignedInt8`) fused.

`lengthOf` maps a kernel function (`String.length`, whose `Int` result is unboxed) over a fused
read: the reifier gives the kernel reference the application's specialized type, so the result is
not stored as a pointer.

`computed` takes its length from an expression of the `andThen` parameter, which the fused decoder
cannot compile, so it stays on the kernel path; its result must be the same either way.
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


u8s : List Int -> Bytes
u8s xs =
    E.encode (E.sequence (List.map E.unsignedInt8 xs))


u16be : Bytes -> Maybe Int
u16be bytes =
    D.decode (D.unsignedInt16 BE) bytes


f32le : Bytes -> Maybe Float
f32le bytes =
    D.decode (D.float32 LE) bytes


mapped : Bytes -> Maybe Int
mapped bytes =
    D.decode (D.map (\x -> x * 2) (D.unsignedInt16 BE)) bytes


lpBytes : Bytes -> Maybe Bytes
lpBytes bytes =
    D.decode (D.unsignedInt8 |> D.andThen (\n -> D.bytes n)) bytes


lpString : Bytes -> Maybe String
lpString bytes =
    D.decode (D.unsignedInt8 |> D.andThen (\n -> D.string n)) bytes


computed : Bytes -> Maybe Bytes
computed bytes =
    D.decode (D.unsignedInt8 |> D.andThen (\n -> D.bytes (n - 1))) bytes


lengthOf : Bytes -> Maybe Int
lengthOf bytes =
    D.decode (D.map String.length (D.string 2)) bytes


bytesToList : Bytes -> List Int
bytesToList b =
    D.decode (D.loop ( Bytes.width b, [] ) step) b |> Maybe.withDefault []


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
