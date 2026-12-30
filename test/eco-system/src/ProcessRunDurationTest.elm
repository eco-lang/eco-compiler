module ProcessRunDurationTest exposing (main)

{-| Checks the `runDuration` of `ChildProcess.run`: a limit that did not kill the child would let a
run go on for ever, and a limit left armed after the child has ended would keep the program running.

  - `killed`: `sleep 10` is stopped with SIGTERM after 200 ms, and the run fails with
    `ProgramError -1` and the output so far.
  - `killed-shell`: the same under the default shell, which may leave `sleep` running behind a
    killed `sh`. A killed run does not wait for the pipes to close.
  - `finished`: a run that ends before its limit of two minutes succeeds, and its timer is
    cancelled. Otherwise the program would wait for the timer, and the harness would time the test
    out.

`fast` says that the run took less than 5 seconds. That is half of the sleep and not something
tighter, because the test runs beside others, and a loaded host can take a second or more to kill
and reap the child.

-}

-- CHECK: killed: ProgramError -1 stdout=before| stderr= fast: True
-- CHECK: killed-shell: ProgramError -1 stdout= stderr= fast: True
-- CHECK: finished: ok stdout=done| stderr= fast: True
-- EXIT: 0

import ChildProcess as P
import ProcessTestHelp exposing (describeRun, noShell, simpleRun)
import Task exposing (Task)
import Time


{-| Runs `task`, and adds to its text whether it took less than `limitMs` milliseconds, with the
time it took if not.
-}
timed : Int -> Task Never String -> Task Never String
timed limitMs task =
    Time.now
        |> Task.andThen
            (\start ->
                task
                    |> Task.andThen
                        (\s ->
                            Time.now
                                |> Task.map
                                    (\end ->
                                        let
                                            elapsed =
                                                Time.posixToMillis end - Time.posixToMillis start
                                        in
                                        s
                                            ++ " fast: "
                                            ++ (if elapsed < limitMs then
                                                    "True"

                                                else
                                                    "False (" ++ String.fromInt elapsed ++ " ms)"
                                               )
                                    )
                        )
            )


main =
    simpleRun
        [ ( "killed"
          , timed 5000
                (describeRun
                    (P.run "sh" [ "-c", "echo before; exec sleep 10" ] { noShell | runDuration = P.Milliseconds 200 })
                )
          )
        , ( "killed-shell"
          , timed 5000
                (describeRun
                    (P.run "sleep" [ "10" ] { noShell | shell = P.DefaultShell, runDuration = P.Milliseconds 200 })
                )
          )
        , ( "finished"
          , timed 5000
                (describeRun
                    (P.run "echo" [ "done" ] { noShell | runDuration = P.Milliseconds 120000 })
                )
          )
        ]
