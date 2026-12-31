module Top exposing (top)

import Bytes.Decode as D
import Bytes.Encode as E
import Mid


top : Int -> Maybe Int
top i =
    D.decode Mid.mid (E.encode (E.sequence [ E.unsignedInt8 i, E.unsignedInt8 3 ]))
