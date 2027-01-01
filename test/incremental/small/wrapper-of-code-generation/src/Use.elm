module Use exposing (start)

import Bytes
import Bytes.Encode as E
import Other


start : Int -> Int
start n =
    if n > 1000 then
        start (n - 7)

    else
        Bytes.width (E.encode (Other.encoder n)) + 1
