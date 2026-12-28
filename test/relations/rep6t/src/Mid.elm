module Mid exposing (run)


run : (a -> Int) -> List a -> Int -> Int
run f xs acc =
    case xs of
        [] ->
            acc

        x :: rest ->
            f x + run f rest (acc + run f (List.drop 2 rest) 1)
