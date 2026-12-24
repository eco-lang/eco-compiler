module TestRunnerHelp exposing (failureText, report, worker)

{-| The programs that test elm-explorations/test need its results on their output, where the
expected lines can be compared. This module runs a `Test` through `Test.Runner`, so that each test
goes through the kernel `Elm.Kernel.Test.runThunk`, and logs the labels of each runner with its
outcome.
-}

import Expect exposing (Expectation)
import Random
import Test exposing (Test)
import Test.Runner
import Test.Runner.Failure


{-| Logs, for each runner, its labels joined by " / " and a list with the `failureText` of each of
its expectations.

When `shapes` is `True` the list says only "pass" or "fail". That is for fuzz tests, whose inputs
differ between backends, so that the text of a failure does too.

A line `only` or `skipping` comes first when the suite uses `Test.only` or `Test.skip`. An invalid
suite logs its message instead of any outcome. The runners are made for
100 runs of a fuzz test and from a fixed seed.

-}
report : Bool -> Test -> ()
report shapes suite =
    case Test.Runner.fromTest 100 (Random.initialSeed 42) suite of
        Test.Runner.Plain runners ->
            List.foldl (\r _ -> logRunner shapes r) () runners

        Test.Runner.Only runners ->
            List.foldl (\r _ -> logRunner shapes r) (Debug.log "only" ()) runners

        Test.Runner.Skipping runners ->
            List.foldl (\r _ -> logRunner shapes r) (Debug.log "skipping" ()) runners

        Test.Runner.Invalid message ->
            Debug.log ("invalid: " ++ message) ()


{-| Runs one runner and logs its outcome under its labels, as `report` describes.
-}
logRunner : Bool -> Test.Runner.Runner -> ()
logRunner shapes runner =
    let
        label =
            String.join " / " (List.reverse runner.labels)

        expectations =
            runner.run ()

        _ =
            if shapes then
                Debug.log label
                    (List.map
                        (\e ->
                            case Test.Runner.getFailureReason e of
                                Nothing ->
                                    "pass"

                                Just _ ->
                                    "fail"
                        )
                        expectations
                    )
                    |> always ()

            else
                Debug.log label (List.map failureText expectations)
                    |> always ()
    in
    ()


{-| Returns "pass", or the description of the failure, the input a fuzz test was given, if any, and
the reason.
-}
failureText : Expectation -> String
failureText expectation =
    case Test.Runner.getFailureReason expectation of
        Nothing ->
            "pass"

        Just failure ->
            asciiOnly <|
                "fail: "
                    ++ failure.description
                    ++ (case failure.given of
                            Nothing ->
                                ""

                            Just g ->
                                " given " ++ g
                       )
                    ++ " reason "
                    ++ reasonText failure.reason


{-| Returns `s` with each character other than a newline and printable ASCII written as `<U+XXXX>`,
because the expected output of a test program is meant to be ASCII only.
-}
asciiOnly : String -> String
asciiOnly s =
    String.foldr
        (\c acc ->
            let
                code =
                    Char.toCode c
            in
            if code == 10 || (code >= 32 && code < 127) then
                String.cons c acc

            else
                "<U+" ++ hex code ++ ">" ++ acc
        )
        ""
        s


{-| Returns `n` in uppercase hexadecimal, padded with zeros to at least four digits.
-}
hex : Int -> String
hex n =
    let
        digit d =
            String.slice d (d + 1) "0123456789ABCDEF"

        go k acc =
            if k == 0 && String.length acc >= 4 then
                acc

            else
                go (k // 16) (digit (modBy 16 k) ++ acc)
    in
    go n ""


{-| Returns the reason of a failure as `Debug.toString` prints it.
-}
reasonText : Test.Runner.Failure.Reason -> String
reasonText reason =
    Debug.toString reason


{-| Creates a program that calls `run` once, in `init`, and then has nothing left to do.
-}
worker : (() -> ()) -> Program () () ()
worker run =
    Platform.worker
        { init = \_ -> ( run (), Cmd.none )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
