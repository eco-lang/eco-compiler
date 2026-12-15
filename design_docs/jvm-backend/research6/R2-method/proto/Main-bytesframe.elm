module Main exposing (main)

import BytesFrame
import Stream
import System
import Task exposing (Task)
import Time


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            let
                args =
                    List.drop 1 env.args

                which =
                    List.head args |> Maybe.withDefault "frame"

                n =
                    args |> List.drop 1 |> List.head |> Maybe.andThen String.toInt |> Maybe.withDefault 15000

                reps =
                    args |> List.drop 2 |> List.head |> Maybe.andThen String.toInt |> Maybe.withDefault 10

                f =
                    if which == "prefixed" then
                        BytesFrame.benchPrefixed

                    else
                        BytesFrame.bench

                once i =
                    Time.now
                        |> Task.andThen
                            (\t0 ->
                                let
                                    ok =
                                        f (n + 0 * Time.posixToMillis t0)
                                in
                                Time.now
                                    |> Task.andThen
                                        (\t1 ->
                                            Stream.logLine
                                                (which
                                                    ++ " run "
                                                    ++ String.fromInt i
                                                    ++ " "
                                                    ++ String.fromInt (Time.posixToMillis t1 - Time.posixToMillis t0)
                                                    ++ " ms ok="
                                                    ++ (if ok then
                                                            "1"

                                                        else
                                                            "0"
                                                       )
                                                )
                                                env.stdout
                                        )
                            )
            in
            List.foldl (\i t -> t |> Task.andThen (\_ -> once i)) (Task.succeed ()) (List.range 1 reps)
        )
