module Lib exposing (keep, nums)


nums : List Int
nums =
    [ 3, 1, 4, 1, 5 ]


keep : Int -> Int
keep n =
    if n > 100 then
        keep (n - 1)

    else
        n * 2
