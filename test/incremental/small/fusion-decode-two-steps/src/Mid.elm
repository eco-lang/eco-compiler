module Mid exposing (mid)

import Bytes.Decode as D
import Lo


mid : D.Decoder Int
mid =
    D.map2 (\a b -> a * 1000 + b) Lo.lo D.unsignedInt8
