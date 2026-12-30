module C exposing (mkAdd)


mkAdd : Int -> Int -> Int
mkAdd n =
    if n > 3 then
        \y -> y + n

    else
        \y -> y * n
