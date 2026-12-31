module Pass exposing (..)

import T


pass : Int -> List (T.Opt a) -> List (T.Opt a)
pass n xs =
    if n > 0 then
        pass (n - 1) xs

    else
        xs


keep : Int -> T.Box a -> List (T.Box a)
keep n x =
    if n > 0 then
        keep (n - 1) x

    else
        [ x, x ]
