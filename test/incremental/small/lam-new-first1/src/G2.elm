module G2 exposing (g2)

import Z


g2 : List Int -> Int
g2 xs =
    Z.each (\x -> x * 7 + 1) xs 0
