module Make exposing (many)

import T


many : Int -> List T.Shape -> List T.Shape
many n acc =
    if n <= 0 then
        acc

    else if n > 5 then
        many (n - 1) (T.Circle (String.fromInt n) :: acc)

    else
        many (n - 2) (T.Square (String.fromInt n) :: acc)
