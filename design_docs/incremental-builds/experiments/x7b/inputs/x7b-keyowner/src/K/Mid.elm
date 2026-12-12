module K.Mid exposing (midOps, midTwice)

{-| X7b input, middle module: imports K.Base only. -}

import K.Base as Base exposing (Op(..))


midTwice : Int -> Int
midTwice x =
    Base.twiceI (\y -> y + 100) x


midOps : List Op
midOps =
    [ Op (\y -> y * 10), Op (Base.mkAdd 7), Op (Base.pick True) ]
