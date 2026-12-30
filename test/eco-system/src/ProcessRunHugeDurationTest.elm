module ProcessRunHugeDurationTest exposing (main)

{-| Checks that a `runDuration` of more than 2147483647 ms, the longest delay a Node.js timer takes,
means no limit. A timer given a delay beyond its range fires after 1 ms, so either of the two longer
limits used here, passed on to a timer, would kill the child at once.

Each run sleeps for 0.2 seconds and prints `done`. The limits are 2147483647, which is still a limit
and must not expire here, and two longer ones. All three runs must reach their end.

-}

-- LINUX-ONLY: uses sh
-- CHECK: limit 2147483647: ok done
-- CHECK: limit 4000000000000: ok done
-- CHECK: limit 9007199254740991: ok done
-- EXIT: 0

import Bytes
import Bytes.Decode
import ChildProcess as P
import Stream
import System
import Task exposing (Task)


{-| Runs the child with a limit of `ms` milliseconds, and returns a line with the limit and the
result.
-}
runWith : Int -> Task x String
runWith ms =
    P.run "sh"
        [ "-c", "sleep 0.2; printf done" ]
        { shell = P.NoShell
        , workingDirectory = P.InheritWorkingDirectory
        , environmentVariables = P.InheritEnvironmentVariables
        , maximumBytesWrittenToStreams = 0
        , runDuration = P.Milliseconds ms
        }
        |> Task.map
            (\r ->
                "ok "
                    ++ (Bytes.Decode.decode (Bytes.Decode.string (Bytes.width r.stdout)) r.stdout
                            |> Maybe.withDefault "?"
                       )
            )
        |> Task.onError
            (\err ->
                Task.succeed <|
                    case err of
                        P.InitError _ ->
                            "InitError"

                        P.ProgramError e ->
                            "ProgramError " ++ String.fromInt e.exitCode
            )
        |> Task.map (\s -> "limit " ++ String.fromInt ms ++ ": " ++ s)


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            [ 2147483647, 4000000000000, 9007199254740991 ]
                |> List.map (\ms -> runWith ms |> Task.andThen (\line -> Stream.logLine line env.stdout))
                |> Task.sequence
                |> Task.map (\_ -> ())
        )
