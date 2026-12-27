module Construct exposing (sized)

{-| Builds values with a constructor that no edit changes, of a type that no edit names.
-}

import BuildType exposing (Build(..))


sized : Int -> List Build -> List Build
sized n acc =
    if n <= 0 then
        acc

    else
        sized (n - 1) (BSized n :: acc)
