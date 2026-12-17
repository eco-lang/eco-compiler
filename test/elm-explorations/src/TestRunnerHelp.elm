module TestRunnerHelp exposing (failureText, report, worker)

{-| Runs a `Test` through `Test.Runner` (so every test goes through the kernel
`Elm.Kernel.Test.runThunk`) and logs each runner's labels with its outcome.
Shared by the elm-explorations/test E2E programs
(plans/eco-0.3.0-elm-explorations-05-test-kernels.md).
-}

import Expect exposing (Expectation)
import Random
import Test exposing (Test)
import Test.Runner
import Test.Runner.Failure


{-| Logs, for each runner, its labels joined by " / " and the failure reasons
of its expectations (`Nothing` for a pass), or only "pass"/"fail" when `shapes`
is True (for fuzz tests, whose inputs differ between backends: ruling M2).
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


{-| The failure of an expectation as one line: "pass", or its description, the
given value and its reason (the custom reason's message spelled out).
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


{-| `s` with every character outside printable ASCII written as `<U+XXXX>`
(the E2E runners compare ASCII output only).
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


reasonText : Test.Runner.Failure.Reason -> String
reasonText reason =
    Debug.toString reason


{-| A worker that runs `report` at init and stops.
-}
worker : (() -> ()) -> Program () () ()
worker run =
    Platform.worker
        { init = \_ -> ( run (), Cmd.none )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
