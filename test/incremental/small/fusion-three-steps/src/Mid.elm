module Mid exposing (mid)

import Bytes.Encode as E
import Lo


mid : Int -> E.Encoder
mid i =
    E.sequence [ Lo.lo i, E.unsignedInt8 9 ]
