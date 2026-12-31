module Z exposing (each)


each : (Int -> Int) -> List Int -> Int -> Int
each f xs acc =
    case xs of
        [] ->
            acc

        x :: rest ->
            if x > 1000 then
                each f rest acc

            else
                each f rest (acc * 3) + f x
