module P4 exposing (sumBy)

import P3


sumBy : (a -> Int) -> List a -> Int
sumBy f xs =
    P3.sumBy f xs
