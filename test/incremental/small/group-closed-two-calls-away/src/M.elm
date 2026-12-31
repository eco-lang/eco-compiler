module M exposing (..)


g : Int -> Int
g x =
    big (x + 1)


big : Int -> Int
big x =
    let
        a0 =
            String.length (String.fromInt (x * 2))

        a1 =
            String.length (String.fromInt (x * 3))

        a2 =
            String.length (String.fromInt (x * 4))

        a3 =
            String.length (String.fromInt (x * 5))

        a4 =
            String.length (String.fromInt (x * 6))

        a5 =
            String.length (String.fromInt (x * 7))
    in
    if x > 3 then
        a0 * a1 + a1 * a2 + a2 * a3 + a3 * a4 + a4 * a5 + a5 * a0 + far (x - 1)

    else
        a0


far : Int -> Int
far x =
    String.length (String.fromInt x)
