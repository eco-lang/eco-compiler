module BytesEncoderSurvivesGCTest exposing (main)

{-| The test is meant to guard the slot kinds of a `Bytes.Encode.unsignedInt16` encoder, which tell
the garbage collector that its number is not a pointer. If they were wrong, a collection between
building the encoders and running them could damage them. The test does not check this, because
eco does not compile it to run in that order.

A list of a thousand encoders is defined first, then a burst of unrelated allocation, then the bytes
the encoders give. Only the width, 2000, is checked, not the bytes. The list repeats one encoder
value.

The burst was meant to force a collection while the encoders wait. It does not depend on the
bytes, nor they on it, so their order in the source does not fix the order in which they run. In
the program eco compiles, the burst runs after the encoding. A pass therefore shows that the
sequence encodes to the right width, and not that encoders survive a collection.

-}

-- CHECK: BytesEncoderSurvivesGCTest: 2000

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Encode as E
import Html exposing (text)


main =
    let
        encoders : List E.Encoder
        encoders =
            List.repeat 1000 (E.unsignedInt16 BE 0xABCD)

        -- Unrelated allocation; the result is unused.
        _ =
            List.range 0 5000
                |> List.map (\n -> String.repeat 20 (String.fromInt n))
                |> String.concat

        bytes : Bytes
        bytes =
            E.encode (E.sequence encoders)

        width : Int
        width =
            Bytes.width bytes

        _ =
            Debug.log "BytesEncoderSurvivesGCTest" width
    in
    text (String.fromInt width)
