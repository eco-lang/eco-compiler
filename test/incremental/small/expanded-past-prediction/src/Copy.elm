module Copy exposing (copy)

import State exposing (IO)


{-| As written it has two parameters, and its type has three. The pass before the monomorphizer predicts that it stays at two: `copyHelp` has two parameters as written, so the call of it here
counts as work. But `copyHelp` itself gets a third one, and then the call is a partial application, and `copy` gets a third one too.
-}
copy : Int -> Int -> IO Int
copy rank var =
    copyHelp rank var
        |> State.andThen
            (\c ->
                restore var
                    |> State.map (\_ -> c)
            )


copyHelp : Int -> Int -> IO Int
copyHelp rank var =
    State.get
        |> State.andThen
            (\n ->
                if n > rank then
                    State.pure var

                else
                    State.put (n + var)
                        |> State.andThen
                            (\_ ->
                                if var > 10 then
                                    State.map (\x -> x + n + rank) (copyHelp rank (var - 10))

                                else
                                    State.pure (var * 2)
                            )
            )


restore : Int -> IO ()
restore var =
    State.get |> State.andThen (\n -> State.put (n - var))
