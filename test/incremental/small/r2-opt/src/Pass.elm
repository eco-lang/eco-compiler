module Pass exposing (pass)

import T


pass : List T.Opt -> Int -> List T.Opt
pass xs n =
    if n > 50 then
        pass (List.drop 1 xs) (n - 1)

    else
        xs
