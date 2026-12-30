module DecodeBytesNegativeLengthTest exposing (main)

{-| A length read from the data that no buffer can satisfy, given to `Bytes.Decode.bytes` and
`Bytes.Decode.string`: -1 (`signedInt32` over `FF FF FF FF`) and 2^32 + 4 (`unsignedInt32` over
`00 00 00 04`, plus 2^32). Enough data follows for a length of 4, so a length cut to 32 bits would
wrongly succeed. The `ok` lines are controls with a length that fits.

`bytes` with a negative length gives `Nothing` (in Elm the DataView constructor throws). `string`
with one gives `Just ""` under Elm, where eco gives `Nothing`; that case is the divergence test
test/eco-divergence/src/DecodeStringNegativeLengthTest.elm.

Native code has two paths to check. eco compiles some decoders into one fused read, which tests the
length with `eco.span.require`; that takes the whole 64-bit length and compares it unsigned. The
`negative` and `ok` decoders, which use the length as it was read, fuse. The `huge` ones compute
theirs from the `andThen` parameter, so they stay on the kernel path. A huge length on the fused
path is therefore not tested here; `test/span-codegen/span_require_huge.mlir` and
`span_require_negative.mlir` check the operation itself.

The expected values are recorded from Elm on node.

-}

-- CHECK: bytes-negative: Nothing
-- CHECK: bytes-huge: Nothing
-- CHECK: bytes-ok: Just 4
-- CHECK: string-huge: Nothing
-- CHECK: string-ok: Just "abcd"

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E


{-| Returns `prefix` as a big-endian 32-bit integer followed by the eight bytes of `abcdefgh`.
-}
input : Int -> Bytes
input prefix =
    E.encode
        (E.sequence
            [ E.unsignedInt32 BE prefix
            , E.string "abcdefgh"
            ]
        )


{-| Decodes as many bytes as the signed prefix says, which is -1 for the prefix used.
-}
bytesNegative : Bytes -> Maybe Bytes
bytesNegative bytes =
    D.decode (D.signedInt32 BE |> D.andThen (\n -> D.bytes n)) bytes


{-| Decodes 2^32 more bytes than the prefix says.
-}
bytesHuge : Bytes -> Maybe Bytes
bytesHuge bytes =
    D.decode (D.unsignedInt32 BE |> D.andThen (\n -> D.bytes (n + 4294967296))) bytes


{-| Decodes as many bytes as the prefix says, which is 4 for the prefix used.
-}
bytesOk : Bytes -> Maybe Bytes
bytesOk bytes =
    D.decode (D.unsignedInt32 BE |> D.andThen (\n -> D.bytes n)) bytes


{-| Decodes a String of 2^32 more bytes than the prefix says.
-}
stringHuge : Bytes -> Maybe String
stringHuge bytes =
    D.decode (D.unsignedInt32 BE |> D.andThen (\n -> D.string (n + 4294967296))) bytes


{-| Decodes a String of as many bytes as the prefix says, which is 4 for the prefix used.
-}
stringOk : Bytes -> Maybe String
stringOk bytes =
    D.decode (D.unsignedInt32 BE |> D.andThen (\n -> D.string n)) bytes


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "bytes-negative" (bytesNegative (input 0xFFFFFFFF) |> Maybe.map Bytes.width)

                    _ =
                        Debug.log "bytes-huge" (bytesHuge (input 4) |> Maybe.map Bytes.width)

                    _ =
                        Debug.log "bytes-ok" (bytesOk (input 4) |> Maybe.map Bytes.width)

                    _ =
                        Debug.log "string-huge" (stringHuge (input 4))

                    _ =
                        Debug.log "string-ok" (stringOk (input 4))
                in
                ( (), Cmd.none )
        , update = \_ _ -> ( (), Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
