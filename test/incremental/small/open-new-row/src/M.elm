module M exposing (..)


type alias Op a =
    { run : a -> Int -> Int, name : String }


mkAdder : Int -> Int -> Int
mkAdder =
    \a -> \b -> a + b


applyTwice : (x -> Int -> Int) -> x -> Int
applyTwice f seed =
    f seed 2


curried : Int -> (Int -> Int -> Int)
curried k =
    if k > 3 then
        \a ->
            let
                c =
                    a * k
            in
            \b -> c + b

    else
        \a -> \b -> a - b


both : (x -> Int -> Int) -> x -> List (Int -> Int)
both f x =
    [ f x, f x ]


ops : Int -> List (Op Int)
ops n =
    [ { run = curried n, name = "c" }, { run = \a -> mkAdder (a + n), name = "m" } ]


m : Int -> String
m n =
    String.fromInt
        (applyTwice mkAdder 5
            + applyTwice (curried n) 6
            + List.sum (List.map (\f -> f n) (both (curried n) 3))
            + List.sum (List.map (\o -> o.run n 2) (ops n))
        )
