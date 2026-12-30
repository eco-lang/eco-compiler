module Pass exposing (drop, pick)

import T


drop : Int -> List T.Shape -> List T.Shape
drop n xs =
    if n <= 0 then
        xs

    else
        case xs of
            [] ->
                []

            _ :: rest ->
                drop (n - 1) rest


pick : Int -> T.Shape -> T.Shape -> T.Shape
pick n a b =
    if n > 0 then
        pick (n - 1) b a

    else
        a
