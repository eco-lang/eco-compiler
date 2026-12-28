module G exposing (each)


each : (a -> b) -> List a -> List b
each f xs =
    case xs of
        [] ->
            []

        x :: rest ->
            f x :: each f rest
