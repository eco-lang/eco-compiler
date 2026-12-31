module P3 exposing (sumBy)

import P2


sumBy : (a -> Int) -> List a -> Int
sumBy f xs =
    P2.sumBy f xs
