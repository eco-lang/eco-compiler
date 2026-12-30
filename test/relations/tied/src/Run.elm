module Run exposing (run)


run h f n acc =
    if n <= 0 then
        acc

    else
        h (\a c -> a + c * 2) f n + run h f (n - 1) (acc + run h f (n - 3) 1)
