module T exposing (P(..), mk, total)


type P
    = P Int Int


mk : Int -> P
mk n =
    if n > 100 then
        mk (n - 1)

    else
        P n (n + 1)


total : P -> Int
total p =
    case p of
        P a b ->
            if a > 100 then
                total (P (a - 1) b)

            else
                a + b
