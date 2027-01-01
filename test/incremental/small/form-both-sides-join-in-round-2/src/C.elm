module C exposing (grow)

import T


grow : List Int -> Int -> Int
grow ns acc =
    case ns of
        [] ->
            acc

        n :: rest ->
            grow rest (acc + T.size n)
