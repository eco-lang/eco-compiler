module B exposing (show)


show : Int -> String
show n =
    if n > 10 then
        show (n - 1)

    else
        String.fromInt (n + 9007199254740992)
