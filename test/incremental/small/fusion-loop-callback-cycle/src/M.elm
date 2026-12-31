module M exposing (g)

import Bytes.Encode as E
import X


g : Int -> E.Encoder
g n =
    E.sequence [ E.unsignedInt8 n, E.unsignedInt8 (X.h (\m -> m + n) n) ]
