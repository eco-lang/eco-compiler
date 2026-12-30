module Callback exposing (run)

{-| Calls `List.filterMap` at `Found`. How the callback's `Maybe` says `Nothing` is that type's null word.
-}

import Make
import Types exposing (Found)


run : List Int -> List Found
run ns =
    List.filterMap Make.callback ns
