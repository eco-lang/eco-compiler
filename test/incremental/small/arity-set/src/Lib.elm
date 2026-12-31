module Lib exposing (opt, same)


opt : Int -> a -> a
opt n x =
    if n > 50 then
        opt (n - 9) x

    else
        x


same : a -> a
same =
    opt 3
