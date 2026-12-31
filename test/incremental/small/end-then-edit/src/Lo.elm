module Lo exposing (lo, unused)


unused : Int -> Int
unused i =
    i * 3


lo : Int -> Int
lo i =
    if i > 100 then
        lo (i - 1)

    else
        i + 7
