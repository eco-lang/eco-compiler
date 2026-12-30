module G exposing (count, each)


each : (a -> b) -> List a -> List b
each f xs =
    case xs of
        [] ->
            []

        x :: rest ->
            f x :: each f rest


count : Int -> List a -> Int
count n xs =
    case xs of
        [] ->
            n

        _ :: rest ->
            count (n + 1) rest
