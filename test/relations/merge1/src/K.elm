module K exposing (Box(..), run)


type Box
    = Wrap (Int -> Int)
    | Nope


run : Box -> Int -> Int
run box x =
    case box of
        Wrap f ->
            f x

        Nope ->
            x
