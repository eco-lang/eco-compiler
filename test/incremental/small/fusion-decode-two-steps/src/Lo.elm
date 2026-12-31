module Lo exposing (lo)

import Bytes.Decode as D


lo : D.Decoder Int
lo =
    D.map (\a -> a + 7) D.unsignedInt8
