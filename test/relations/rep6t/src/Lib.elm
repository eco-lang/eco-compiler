module Lib exposing (tw)

import Mid


tw : (a -> Int) -> Int -> List a -> Int
tw g k xs =
    Mid.run (\x -> g x * 3 + k) xs 0
