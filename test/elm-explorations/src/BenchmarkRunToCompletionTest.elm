module BenchmarkRunToCompletionTest exposing (main)

{-| A benchmark suite steps to completion with `Benchmark.step` and `Benchmark.done`: warm-up, the
choice of a sample size, 125 samples, then the trend fitted to them. A measurement that failed, or
a run that never became done, would go unnoticed in the tests of single samples.

The status may be a success or an analysis error, since the fit depends on the timings, but not a
measurement error.

The suite holds one operation on purpose. Each operation costs a roughly fixed amount of measured
time however fast it is (the warm-up, then 125 samples sized to a target time), so a `compare` or
a second `benchmark` would make the test too slow.

-}

-- CHECK: done: True
-- CHECK: suite/sum: "{{success|analysis-error}}"
-- CHECK-NOT: measurement-error

import Benchmark exposing (Benchmark)
import Benchmark.Reporting as Reporting
import Benchmark.Status as Status
import Task


{-| The end of the run, carrying the finished suite.
-}
type Msg
    = Finished Benchmark


{-| A group named `suite` with the one benchmark `sum`.
-}
suite : Benchmark
suite =
    Benchmark.describe "suite"
        [ Benchmark.benchmark "sum" (\_ -> List.sum (List.range 1 10)) ]


{-| Steps `b` until `Benchmark.done` holds for it.
-}
runAll : Benchmark -> Task.Task Never Benchmark
runAll b =
    if Benchmark.done b then
        Task.succeed b

    else
        Benchmark.step b |> Task.andThen runAll


{-| Returns the word logged for a status. `other` stands for a benchmark that has not finished.
-}
statusWord : Status.Status -> String
statusWord status =
    case status of
        Status.Success _ _ ->
            "success"

        Status.Failure (Status.AnalysisError _) ->
            "analysis-error"

        Status.Failure (Status.MeasurementError _) ->
            "measurement-error"

        _ ->
            "other"


{-| Logs the status word of each benchmark in a report, labelled with `prefix` and its path of
names.
-}
logReport : String -> Reporting.Report -> ()
logReport prefix report =
    case report of
        Reporting.Single name status ->
            always () (Debug.log (prefix ++ name) (statusWord status))

        Reporting.Series name entries ->
            List.foldl
                (\( entry, status ) _ -> always () (Debug.log (prefix ++ name ++ "/" ++ entry) (statusWord status)))
                ()
                entries

        Reporting.Group name reports ->
            List.foldl (\r _ -> logReport (prefix ++ name ++ "/") r) () reports


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), Task.perform Finished (runAll suite) )
        , update =
            \msg model ->
                case msg of
                    Finished b ->
                        let
                            _ =
                                Debug.log "done" (Benchmark.done b)

                            _ =
                                logReport "" (Reporting.fromBenchmark b)
                        in
                        ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
