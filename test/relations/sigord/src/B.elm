module B exposing (b)

import C
import G


b : Int -> List Int -> List Int
b n xs =
    G.each (C.mkAdd n) xs
