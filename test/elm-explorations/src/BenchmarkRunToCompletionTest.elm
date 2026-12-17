module BenchmarkRunToCompletionTest exposing (main)

{-| A whole benchmark suite steps to completion with `Benchmark.step` / `Benchmark.done`
(plans/eco-0.3.0-elm-explorations-06-benchmark-kernel.md, test 3): warm-up, sizing and the 125
samples, then the trend fit. The status words allow an analysis error (the fit depends on the
timings) but never a measurement error. One operation only: with the plan's three (a `benchmark`
and a two-entry `compare`) the test took about 37 s on the JIT and 45 s under eco's JS target, above the
plan's 30 s limit, as each operation costs a fixed amount of measured time (warm-up, then 125
samples sized to a target time), however fast it is.

-}

-- CHECK: done: True
-- CHECK: suite/sum: "{{success|analysis-error}}"
-- CHECK-NOT: measurement-error

import Benchmark exposing (Benchmark)
import Benchmark.Reporting as Reporting
import Benchmark.Status as Status
import Task


type Msg
    = Finished Benchmark


suite : Benchmark
suite =
    Benchmark.describe "suite"
        [ Benchmark.benchmark "sum" (\_ -> List.sum (List.range 1 10)) ]


runAll : Benchmark -> Task.Task Never Benchmark
runAll b =
    if Benchmark.done b then
        Task.succeed b

    else
        Benchmark.step b |> Task.andThen runAll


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
