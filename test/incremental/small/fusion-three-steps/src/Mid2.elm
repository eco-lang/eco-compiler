module Mid2 exposing (mid2)

import Bytes.Encode as E
import Mid


mid2 : Int -> E.Encoder
mid2 i =
    E.sequence [ Mid.mid (i + 1) ]
