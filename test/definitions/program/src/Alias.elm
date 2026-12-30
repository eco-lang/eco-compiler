module Alias exposing (first, plain, renamed)

import Base


{-| Has the first type variable of the program, whose id is where the supply
starts. The state file must treat it as any other, and not as the one that stands
for the boxed variables (`TypeIds.boxedMVarId`).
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
