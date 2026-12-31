module Y exposing (k)

import Bytes.Encode as E


k : (Int -> E.Encoder) -> Int -> E.Encoder
k f n =
    if n > 50 then
        E.sequence [ k f (n - 1), E.unsignedInt8 n ]

    else
        E.sequence [ E.unsignedInt8 n, E.unsignedInt8 4 ]
