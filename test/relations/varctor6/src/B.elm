module B exposing (b)


type Box
    = Wrap (Int -> Int)
    | Nope


b : Int -> List Int -> List Int
b n xs =
    List.map (run n) (List.map (if n > 5 then Wrap else (\_ -> Nope)) [])


run : Int -> Box -> Int
run x box =
    case box of
        Wrap f ->
            f x

        Nope ->
            x
