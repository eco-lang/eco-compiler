module State exposing (State, andThen, get, map, put, run, traverse)


type State s a
    = State (s -> ( a, s ))


run : s -> State s a -> ( a, s )
run s (State f) =
    f s


succeed : a -> State s a
succeed a =
    State (\s -> ( a, s ))


get : State s s
get =
    State (\s -> ( s, s ))


put : s -> State s ()
put s =
    State (\_ -> ( (), s ))


andThen : (a -> State s b) -> State s a -> State s b
andThen f (State g) =
    State
        (\s ->
            let
                ( a, s2 ) =
                    g s
            in
            run s2 (f a)
        )


map : (a -> b) -> State s a -> State s b
map f st =
    andThen (f >> succeed) st


traverse : (a -> State s b) -> List a -> State s (List b)
traverse f xs =
    case xs of
        [] ->
            succeed []

        x :: rest ->
            f x |> andThen (\y -> map ((::) y) (traverse f rest))
