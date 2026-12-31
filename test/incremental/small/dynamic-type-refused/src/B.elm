module B exposing (..)


type Deep
    = D Int
    | C


type Mid
    = M Int Deep
    | MM


type Mid2
    = N Int Mid
    | NN


type Inner
    = X Int
    | XX Mid2


pick : List Inner -> List Inner
pick xs =
    if List.length xs > 5 then
        pick (List.drop 1 xs)

    else
        List.reverse xs
