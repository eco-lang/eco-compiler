module C exposing (y)
y : Int -> List String
y n =
    List.map (\f -> String.fromInt (f n)) [ p n, q n ]
p : Int -> Int -> Int
p a b = if a <= 0 then b else p (a - 1) (b * 3 + a)
q : Int -> Int -> Int
q a b = if a <= 0 then b else q (a - 1) (b * 5 - a)
