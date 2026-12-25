module Alias exposing (first, plain, renamed)

import Base


{-| Has the first type variable of the program, so that no edit of another module
changes that one's class: the state file is not used when it does
(`SpecState.entryOf`).
-}
first : a -> a
first x =
    x


{-| A bare reference: the pre-mono passes put its target where it is named, so
that no body names it any more.
-}
renamed : Int -> Int
renamed =
    Base.inc


plain : Int -> Int
plain n =
    n * 7
