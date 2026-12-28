module RandomMaybeMsgTest exposing (main)

{-| `Random.generate` in a program whose message type is `Maybe String`. The
runtime must not take the value apart: it can be stored as the String alone, and
`Just ""` is not `Nothing`.
-}

-- CHECK: got: Just "x"
-- CHECK: got: Just ""
-- CHECK: got: Nothing
-- CHECK: got: Just "mapped"

import Platform
import Random


constant : Maybe String -> Cmd (Maybe String)
constant value =
    Random.generate identity (Random.constant value)


step : Int -> ( Int, Cmd (Maybe String) )
step count =
    ( count + 1
    , case count of
        0 ->
            constant (Just "x")

        1 ->
            constant (Just "")

        2 ->
            constant Nothing

        3 ->
            Cmd.map (Maybe.map (\_ -> "mapped")) (constant (Just "y"))

        _ ->
            Cmd.none
    )


main : Program () Int (Maybe String)
main =
    Platform.worker
        { init = \_ -> step 0
        , update =
            \msg count ->
                let
                    _ =
                        Debug.log "got" msg
                in
                step count
        , subscriptions = \_ -> Sub.none
        }
