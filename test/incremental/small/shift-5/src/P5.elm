module P5 exposing (sumBy)

import P4


sumBy : (a -> Int) -> List a -> Int
sumBy f xs =
    P4.sumBy f xs
