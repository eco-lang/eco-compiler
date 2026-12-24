module SystemEnvironmentWorkerTest exposing (main)

{-| A `Platform.worker` whose flags are `()` must still reach the program's environment, through
`System.environment`, and be able to do IO with it. The eco compiler is such a program.

The worker reads its own program file with `FileSystem`, asks `Terminal` whether standard output is
a terminal (it is not under the test runner), makes a request with `Http.Stream.task`, and writes to
both standard output and standard error with `Stream`.

-}

-- CHECK: args >= 1: True
-- CHECK: read own program: True
-- CHECK: stdout is a terminal: False
-- CHECK: http status: 200
-- CHECK: stderr line
-- EXIT: 0

import Bytes
import Dict
import FileSystem
import Http
import Http.Method
import Http.Stream
import HttpStreamTestHelp as H
import Stream
import System
import Task exposing (Task)
import Terminal
import TestServerConfig


{-| Returns "True" or "False".
-}
boolString : Bool -> String
boolString b =
    if b then
        "True"

    else
        "False"


{-| A request to the test server for 16 bytes, giving the status code of the response as text, or
"failed" when there is no response with a status.
-}
httpStatus : Task x String
httpStatus =
    TestServerConfig.server
        |> Task.andThen
            (\server ->
                Http.Stream.task
                    { method = Http.Method.GET
                    , headers = []
                    , url = H.url server "/bytes/16"
                    , body = Http.Stream.emptyBody
                    , resolver =
                        Http.Stream.streamResolver
                            (\response ->
                                case response of
                                    Http.GoodStatus_ meta _ ->
                                        Ok (String.fromInt meta.statusCode)

                                    Http.BadStatus_ meta _ ->
                                        Ok (String.fromInt meta.statusCode)

                                    _ ->
                                        Ok "failed"
                            )
                    , timeout = Nothing
                    }
            )


{-| The work of the program: it gathers the results, then logs them on standard output and one more
line on standard error.
-}
run : Task Never ()
run =
    System.environment
        |> Task.andThen
            (\env ->
                FileSystem.readFile env.applicationPath
                    |> Task.map (\bytes -> Bytes.width bytes > 0)
                    |> Task.onError (\_ -> Task.succeed False)
                    |> Task.andThen
                        (\readOwn ->
                            Terminal.isTerminal Terminal.Stdout
                                |> Task.andThen
                                    (\tty ->
                                        httpStatus
                                            |> Task.andThen
                                                (\status ->
                                                    Stream.logLine
                                                        (String.join "\n"
                                                            [ "args >= 1: " ++ boolString (List.length env.args >= 1)
                                                            , "read own program: " ++ boolString readOwn
                                                            , "stdout is a terminal: " ++ boolString tty
                                                            , "http status: " ++ status
                                                            ]
                                                        )
                                                        env.stdout
                                                )
                                    )
                        )
                    |> Task.andThen (\_ -> Stream.logLine "stderr line" env.stderr)
            )


main : Platform.Program () () ()
main =
    Platform.worker
        { init = \() -> ( (), Task.perform (\_ -> ()) run )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
