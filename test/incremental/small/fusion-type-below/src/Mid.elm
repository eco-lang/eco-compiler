module Mid exposing (mid)

import Bytes.Encode as E
import Lo
import Make


mid : Int -> E.Encoder
mid i =
    E.sequence [ Lo.lo (Make.make i), E.unsignedInt8 9 ]
