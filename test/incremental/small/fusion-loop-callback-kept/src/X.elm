module X exposing (h)


h : (Int -> Int) -> Int -> Int
h f n =
    f n + 3
