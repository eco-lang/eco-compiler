module StateUse exposing (results)

import State exposing (State)


fresh : State Int Int
fresh =
    State.get |> State.andThen (\n -> State.map (always n) (State.put (n + 1)))


tag : String -> State Int String
tag s =
    State.map (\n -> s ++ String.fromInt n) fresh


results : Int -> List String
results n =
    let
        ( names, last ) =
            State.run n (State.traverse tag [ "a", "b", "c" ])

        go k acc =
            if k <= 0 then
                acc

            else
                go (k - 1) (acc + k * last)
    in
    [ String.join "" names, String.fromInt (go n 0) ]
