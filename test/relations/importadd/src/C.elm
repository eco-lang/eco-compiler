module C exposing (c)

import B
import G


c : Int -> List Int -> List Int
c n xs =
    List.map (\x -> x - n) (G.each B.step xs)
