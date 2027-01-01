module W exposing (w)

import B


w : Int -> String
w n =
    String.fromInt (B.f3 n 2)
