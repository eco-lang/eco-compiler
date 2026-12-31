module B exposing (enc)

import Bytes
import Bytes.Encode as E
import M


enc : Int -> Int
enc n =
    Bytes.width (E.encode (E.sequence [ M.g n, E.unsignedInt8 n ]))
