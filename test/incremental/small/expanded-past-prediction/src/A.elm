module A exposing (run)

import Copy
import State exposing (IO)


run : Int -> IO Int
run n =
    Copy.copy 100 n |> State.andThen (\x -> Copy.copy x n)
