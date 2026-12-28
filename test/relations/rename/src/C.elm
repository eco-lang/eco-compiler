module C exposing (c)

import G


c : Int -> List Int -> List Int
c n xs =
    List.foldr (\x acc -> (x - n) :: acc) [] (G.each (\y -> y - n * 2) xs)
