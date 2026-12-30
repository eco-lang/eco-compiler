module NumFloat exposing (results)

import NumGen


tau : Float
tau =
    2 * pi


newton : Float -> Float -> Int -> Float
newton target guess n =
    if n <= 0 then
        guess

    else
        newton target ((guess + target / guess) / 2) (n - 1)


results : Int -> List String
results n =
    let
        x =
            toFloat n
    in
    [ String.fromFloat (NumGen.poly x 0.5)
    , String.fromInt (round (newton x 1 8 * 1000))
    , String.fromInt (round (NumGen.sumBy (\k -> k * tau) [ 1, x ]))
    , NumGen.glue "a" "b"
    , String.fromInt (List.length (NumGen.glue [ n ] [ 1, 2 ]))
    , NumGen.clampTo "m" "z"
    , String.fromFloat (NumGen.power x 3)
    ]
