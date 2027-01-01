module Apply exposing (keep, one, three, two, within)

{-| Each of these calls a function that it gets. Where the program gives one only one function, the compiler calls that one directly,
and reads its annotation for that.
-}


one : (a -> b) -> a -> b
one f x =
    f x


two : (a -> b -> c) -> a -> b -> c
two f x y =
    f x y


three : (a -> b -> c -> d) -> ( a, b, c ) -> d
three f ( x, y, z ) =
    f x y z


within : (a -> b) -> List a -> List b
within f xs =
    case xs of
        [] ->
            []

        x :: rest ->
            f x :: within f rest


keep : (a -> Maybe b) -> b -> a -> b
keep f other x =
    case f x of
        Just y ->
            y

        Nothing ->
            other
