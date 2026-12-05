module DecodeStringNegativeLengthTest exposing (main)

{-| `Bytes.Decode.string` with a negative length read from the data (`signedInt32` over
`FF FF FF FF`) gives `Nothing` in eco and `Just ""` in Elm.

Elm's `_Bytes_read_string` (elm/bytes, and eco's JS override of it) loops while
`offset < offset + length`, which with a negative length runs no iteration, so it returns the empty
string with the offset unchanged; it never checks the length. `Bytes.Decode.bytes` with the same
length gives `Nothing` in Elm too (the DataView constructor throws), as
test/elm-conformance/src/DecodeBytesNegativeLengthTest.elm checks.

eco keeps `Nothing` for both, by decision (2026-12-02, plans/eco-span-01 §8): eco's C++ kernel
(`Elm_Kernel_Bytes_read_string`, BytesExports.cpp) rejects a negative length, and so does a fused
decode, whose `eco.span.require` compares unsigned (BFOPS_013).
-}

-- DIVERGENCE: Elm decodes `string -1` to Just ""; eco gives Nothing, as for `bytes -1`
-- CHECK: string-negative: Nothing
-- CHECK-MLIR: eco.string.utf8_decode

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E


input : Bytes
input =
    E.encode (E.sequence [ E.unsignedInt32 BE 0xFFFFFFFF, E.string "abcdefgh" ])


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
