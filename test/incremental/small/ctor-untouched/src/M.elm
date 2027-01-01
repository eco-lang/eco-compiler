module M exposing (..)


type Wrap
    = Wrap (Int -> Int)
    | NoWrap


sumTo : Int -> Int
sumTo n =
    if n <= 0 then
        0

    else
        n + sumTo (n - 1)


run : Wrap -> Int -> Int
run w n =
    case w of
        Wrap f ->
            f n + sumTo n

        NoWrap ->
            sumTo n


one : Int -> Wrap
one k =
    Wrap (\a -> a + k)


two : Int -> Wrap
two k =
    if k > 2 then
        Wrap (\a -> a * k)

    else
        NoWrap


m : Int -> String
m n =
    String.fromInt (run (one n) 3 + run (two n) 4)
