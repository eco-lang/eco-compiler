module C exposing (y)
y : Int -> List String
y n =
    if pick n 1 == pick (n + 1) 1 then [ "s" ] else [ "d" ]
pick : Int -> (Int -> Int)
pick n = if n > 3 then p n else p 4
p : Int -> Int -> Int
p a b = if a <= 0 then b else p (a - 1) (b * 3 + a)
