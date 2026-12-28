module C exposing (c)

import K exposing (Box(..))


c : Int -> List Int -> List Int
c n xs =
    List.map (K.run (mk n)) xs


mk : Int -> Box
mk n =
    if n > 3 then
        Wrap (\y -> y - n)

    else
        Nope
