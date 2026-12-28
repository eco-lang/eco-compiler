module C exposing (c)


type Box
    = Wrap (Int -> Int)
    | Nope


c : Int -> List Int -> List Int
c n xs =
    List.map (run (mk n)) xs


mk : Int -> Box
mk n =
    if n > 3 then
        Wrap (\y -> y - n)

    else
        Nope


run : Box -> Int -> Int
run box x =
    case box of
        Wrap f ->
            f x

        Nope ->
            x
