module State exposing (IO, andThen, get, map, pure, put)


type alias IO a =
    Int -> ( Int, a )


pure : a -> IO a
pure x s =
    ( s, x )


get : IO Int
get s =
    ( s, s )


put : Int -> IO ()
put new _ =
    ( new, () )


map : (a -> b) -> IO a -> IO b
map f ma s =
    case ma s of
        ( s1, a ) ->
            ( s1, f a )


andThen : (a -> IO b) -> IO a -> IO b
andThen f ma s =
    case ma s of
        ( s1, a ) ->
            f a s1
