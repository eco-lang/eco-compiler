module Third exposing (mark)

import Bytes.Encode as E


mark : Int -> E.Encoder
mark n =
    if n > 40 then
        mark (n - 3)

    else
        E.unsignedInt8 n
