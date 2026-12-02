module DecodeBytesNegativeLengthTest exposing (main)

{-| A length read from the data that no buffer can satisfy, given to `Bytes.Decode.bytes` and
`Bytes.Decode.string`: -1 (`signedInt32` over `FF FF FF FF`) and 2^32 + 4 (`unsignedInt32` over
`00 00 00 04`, plus 2^32). Each decode is followed by enough data for a truncated length (4) to
fit, so a length cut to 32 bits would wrongly succeed. The `ok` lines are controls with a length
that fits. Recorded from Elm on node.

`bytes` with a negative length gives `Nothing` (the DataView constructor throws). `string` with
one gives `Just ""` under Elm, where eco keeps `Nothing`; that case is the divergence test
test/eco-divergence/src/DecodeStringNegativeLengthTest.elm.

For eco's fused decoders (BytesFusion) the guard is `eco.span.require`, which takes the
untruncated `i64` length and compares unsigned (plans/eco-span-01 D4, BFOPS_013); before, the
length was truncated to `i32` first, so 2^32 + 4 became 4 and passed. The `negative` and `ok`
decoders fuse (the reifier reads the inlined `andThen` and kernel reads); the `huge` ones, whose
length is computed from the `andThen` parameter, stay on the kernel path. So both paths are checked
here against the recorded Elm output; test/span-codegen/span_require_huge.mlir and
span_require_negative.mlir check the require itself.
-}

-- CHECK: bytes-negative: Nothing
-- CHECK: bytes-huge: Nothing
-- CHECK: bytes-ok: Just 4
-- CHECK: string-huge: Nothing
-- CHECK: string-ok: Just "abcd"

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E


input : Int -> Bytes
input prefix =
    E.encode
        (E.sequence
            [ E.unsignedInt32 BE prefix
            , E.string "abcdefgh"
            ]
        )


bytesNegative : Bytes -> Maybe Bytes
bytesNegative bytes =
    D.decode (D.signedInt32 BE |> D.andThen (\n -> D.bytes n)) bytes


bytesHuge : Bytes -> Maybe Bytes
bytesHuge bytes =
    D.decode (D.unsignedInt32 BE |> D.andThen (\n -> D.bytes (n + 4294967296))) bytes


bytesOk : Bytes -> Maybe Bytes
bytesOk bytes =
    D.decode (D.unsignedInt32 BE |> D.andThen (\n -> D.bytes n)) bytes


stringHuge : Bytes -> Maybe String
stringHuge bytes =
    D.decode (D.unsignedInt32 BE |> D.andThen (\n -> D.string (n + 4294967296))) bytes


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
