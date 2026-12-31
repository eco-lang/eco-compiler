module X exposing (h)

import Bytes.Encode as E
import Y


h : (Int -> E.Encoder) -> Int -> E.Encoder
h f n =
    if n > 100 then
        E.sequence [ h f (n - 1), E.unsignedInt8 n ]

    else
        E.sequence [ Y.k f n, E.unsignedInt8 3 ]
