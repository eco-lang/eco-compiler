module En exposing (..)

import Bytes.Encode as BE


en : Int -> BE.Encoder
en n =
    BE.sequence [ BE.unsignedInt8 n, BE.unsignedInt8 (n + 1) ]
