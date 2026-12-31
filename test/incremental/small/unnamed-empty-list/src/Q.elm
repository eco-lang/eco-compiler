module Q exposing (..)

import P


q : Int -> Int
q x =
    P.run Nothing x + P.keep [] x
