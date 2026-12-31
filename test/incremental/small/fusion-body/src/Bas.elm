module Bas exposing (..)

import Bytes
import Bytes.Encode as BE
import En


go : Int -> String
go n =
    if n > 100 then
        go (n - 1)

    else
        String.fromInt (Bytes.width (BE.encode (BE.sequence [ En.en n, BE.unsignedInt8 n ])))
