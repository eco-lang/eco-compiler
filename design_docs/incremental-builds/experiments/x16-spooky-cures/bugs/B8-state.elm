module Main exposing (main)

import Html exposing (text)


type State s a
    = State (s -> ( a, s ))


run : s -> State s a -> ( a, s )
run s (State f) =
    f s


succeed : a -> State s a
succeed a =
    let
        v =
            State (\s -> ( a, s ))
    in
    v


main =
    let
        _ =
            Debug.log "r" (run 4 (succeed "x"))
    in
    text "done"
