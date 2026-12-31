module M exposing (g)

import Bytes.Encode as E
import X


g : Int -> E.Encoder
g n =
    E.sequence [ E.unsignedInt8 n, X.h (\m -> E.unsignedInt8 (m + n)) n ]
