module Mid exposing (conv)


conv : (Char -> Char) -> Int -> String -> String
conv f n s =
    if n <= 0 then
        s

    else
        conv f (n - 1) (String.map f s)
