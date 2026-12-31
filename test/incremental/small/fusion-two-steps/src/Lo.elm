module Lo exposing (lo)

import Bytes.Encode as E


lo : Int -> E.Encoder
lo i =
    E.sequence [ E.unsignedInt8 i, E.unsignedInt8 7 ]
