module Param exposing (copies)

{-| Takes a `SecondCtor` as a parameter and only puts it into a list. The function's logical types
describe the parameter as long as its type has one constructor.
-}

import Types exposing (SecondCtor)


copies : Int -> SecondCtor -> List SecondCtor -> List SecondCtor
copies n it acc =
    if n <= 0 then
        acc

    else
        copies (n - 1) it (it :: acc)
