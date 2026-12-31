module B exposing (enc)

import Bytes
import Bytes.Encode as E
import M


enc : List Int -> Int
enc items =
    Bytes.width (E.encode (E.sequence (List.map M.g items)))
