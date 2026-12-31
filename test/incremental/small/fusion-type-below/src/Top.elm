module Top exposing (top)

import Bytes
import Bytes.Decode as D
import Bytes.Encode as E
import Mid


top : Int -> Maybe Int
top i =
    D.decode (D.map2 (\a b -> a * 1000 + b) D.unsignedInt8 D.unsignedInt8) (E.encode (Mid.mid i))
