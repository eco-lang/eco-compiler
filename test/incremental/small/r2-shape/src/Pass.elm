module Pass exposing (pass)

import T


pass : List (Maybe T.Shape) -> Int -> List (Maybe T.Shape)
pass xs n =
    if n > 50 then
        pass (List.drop 1 xs) (n - 1)

    else
        xs
