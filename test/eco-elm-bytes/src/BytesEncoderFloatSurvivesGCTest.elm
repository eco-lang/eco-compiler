module BytesEncoderFloatSurvivesGCTest exposing (main)

{-| The test is meant to guard the slot kinds of a `Bytes.Encode.float64` encoder, which tell the
garbage collector that its number is not a pointer. If they were wrong, a collection between
building the encoder and running it could damage the Float. The test does not check this, because
eco does not compile it to run in that order.

The encoder for `2.718281828459045`, little-endian, is defined first, then a burst of unrelated
allocation, then the bytes the encoder gives. The logged `True` says that the decoded Float equals
the original.

The burst was meant to force a collection while the encoder waits. It does not depend on the
bytes, nor they on it, so their order in the source does not fix the order in which they run. In
the program eco compiles, the burst runs after the decoding. A pass therefore shows that the Float
comes back from encoding and decoding, and not that an encoder survives a collection.

-}

-- CHECK: BytesEncoderFloatSurvivesGCTest: True

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


main =
    let
        original : Float
        original =
            2.718281828459045

        encoder : E.Encoder
        encoder =
            E.float64 LE original

        -- Unrelated allocation; the result is unused.
        _ =
            List.range 0 5000
                |> List.map (\n -> String.repeat 20 (String.fromInt n))
                |> String.concat

        bytes : Bytes
        bytes =
            E.encode encoder

        decoded : Float
        decoded =
            D.decode (D.float64 LE) bytes
                |> Maybe.withDefault 0.0

        match : Bool
        match =
            decoded == original

        _ =
            Debug.log "BytesEncoderFloatSurvivesGCTest" match
    in
    text (String.fromFloat decoded)
