module EncodeLib exposing (encodeSecond)

{-| An encoder that code generation copies into the call of `Bytes.Encode.encode` in `Encode`.
-}

import Bytes.Encode as BE
import Types exposing (Encoded(..))


{-| Writes the second field several times, and does not read the first. Fusion can copy it: it takes its
argument apart in the pattern and not in a `case`.
-}
encodeSecond : Encoded -> BE.Encoder
encodeSecond (Encoded _ b) =
    BE.sequence
        [ BE.unsignedInt8 b
        , BE.unsignedInt8 (b * 2 + 1)
        , BE.unsignedInt8 (b * b + 3)
        , BE.unsignedInt8 7
        ]
