module DecodeStringNegativeLengthTest exposing (main)

{-| `Bytes.Decode.string` with a negative length read from the data (`signedInt32` over
`FF FF FF FF`) gives `Nothing` in a native eco program and `Just ""` in Elm.

Elm's `_Bytes_read_string` never checks the length. It loops while the offset is below
`offset + length`, which for a negative length is not even once, and returns the empty string with
the offset unchanged; eco's JavaScript override of it does the same. `Bytes.Decode.bytes` with
the same length gives `Nothing` in Elm too, because the DataView constructor throws, as
test/elm-conformance/src/DecodeBytesNegativeLengthTest.elm checks.

Natively eco deliberately gives `Nothing` for both. Its kernel `Elm_Kernel_Bytes_read_string`
rejects a negative length, and so does a decoder compiled into a fused read, whose
`eco.span.require` compares the length unsigned. The CHECK-MLIR line shows that this program takes
the fused path.

-}

-- DIVERGENCE: Elm decodes `string -1` to Just ""; eco gives Nothing, as for `bytes -1`
-- CHECK: string-negative: Nothing
-- CHECK-MLIR: eco.string.utf8_decode

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E


{-| Four `FF` bytes, which are -1 as a signed 32-bit integer, and eight bytes of text after them.
-}
input : Bytes
input =
    E.encode (E.sequence [ E.unsignedInt32 BE 0xFFFFFFFF, E.string "abcdefgh" ])


{-| Decodes a signed 32-bit length and then a string of that length.
-}
stringNegative : Bytes -> Maybe String
stringNegative bytes =
    D.decode (D.signedInt32 BE |> D.andThen (\n -> D.string n)) bytes


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "string-negative" (stringNegative input)
                in
                ( (), Cmd.none )
        , update = \_ _ -> ( (), Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
