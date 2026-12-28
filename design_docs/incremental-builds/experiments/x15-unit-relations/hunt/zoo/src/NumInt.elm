module NumInt exposing (gcd, results)

import NumGen


gcd : Int -> Int -> Int
gcd a b =
    if b == 0 then
        a

    else
        gcd b (modBy b a)


isEven : Int -> Bool
isEven n =
    if n == 0 then
        True

    else
        isOdd (n - 1)


isOdd : Int -> Bool
isOdd n =
    if n == 0 then
        False

    else
        isEven (n - 1)


results : Int -> List String
results n =
    [ String.fromInt (NumGen.sumBy (\k -> k * k) (List.range 1 n))
    , String.fromInt (NumGen.poly n 2)
    , String.fromInt (gcd (n * 12) 18)
    , String.fromInt (NumGen.power 2 n)
    , if isEven n then
        "even"

      else
        "odd"
    ]
