module Null exposing (countNothing)

{-| Matches a `Maybe Payload` and ignores the payload. The test compares with the type's null word.
-}

import Types exposing (Payload)


countNothing : List (Maybe Payload) -> Int -> Int
countNothing items n =
    case items of
        [] ->
            n

        Nothing :: rest ->
            countNothing rest (n + 1)

        _ :: rest ->
            countNothing rest n
