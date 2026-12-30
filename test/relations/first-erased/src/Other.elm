module Other exposing (make, show)


type P
    = P Int Int
    | Z


make : Int -> P
make n =
    if n > 10 then
        make (n - 1)

    else if n > 3 then
        P n n

    else
        Z


show : Int -> P -> String
show n p =
    if n > 0 then
        show (n - 1) p

    else
        case p of
            P a b ->
                String.fromInt (a + b)

            Z ->
                "z"
