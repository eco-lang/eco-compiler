module P2 exposing (sumBy)

import P1


sumBy : (a -> Int) -> List a -> Int
sumBy f xs =
    P1.sumBy f xs
