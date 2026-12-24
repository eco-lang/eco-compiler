module TestRunnerSuiteTest exposing (main)

{-| The parts of elm-explorations/test could each work alone and still fail together. This program
runs one suite that mixes them, as a test runner does, to show that the package works as a whole on
each backend.

The suite holds passing and failing unit tests, passing and failing fuzz tests, `Test.Html` queries
and an event, a todo and a skipped test. The skipped test makes `Test.Runner.fromTest` return
`Skipping`, and has no runner of its own. The program runs the suite twice: `TestRunnerHelp.report`
logs each outcome, and `summary` logs the outcomes as one list and the totals. Failures are logged
only as "fail", because the inputs of a failing fuzz test differ between backends.

-}

-- CHECK: skipping: ()
-- CHECK: suite / unit / passes: ["pass"]
-- CHECK: suite / unit / fails: ["fail"]
-- CHECK: suite / unit: ["fail"]
-- CHECK: suite / fuzz / reverse twice: ["pass"]
-- CHECK: suite / fuzz / max is at least both: ["pass"]
-- CHECK: suite / fuzz / fails on a long string: ["fail"]
-- CHECK: suite / html / count items: ["pass"]
-- CHECK: suite / html / has class: ["pass"]
-- CHECK: suite / html / click: ["pass"]
-- CHECK: suite / html / missing: ["fail"]
-- CHECK: runners: "skipping"
-- CHECK: outcomes: [("suite / unit / passes",True),("suite / unit / fails",False),("suite / unit",False),("suite / fuzz / reverse twice",True),("suite / fuzz / max is at least both",True),("suite / fuzz / fails on a long string",False),("suite / html / count items",True),("suite / html / has class",True),("suite / html / click",True),("suite / html / missing",False)]
-- CHECK: totals: (6,4)

import Expect
import Fuzz
import Html exposing (button, div, li, text, ul)
import Html.Attributes exposing (class, id)
import Html.Events exposing (onClick)
import Random
import Test exposing (Test, describe, fuzz, fuzz2, test)
import Test.Html.Event as Event
import Test.Html.Query as Query
import Test.Html.Selector as Selector
import Test.Runner
import TestRunnerHelp


{-| The message of the button in `view`.
-}
type Msg
    = Add Int


{-| A list of three items and a button that sends `Add 1`.
-}
view : Html.Html Msg
view =
    div [ id "root" ]
        [ ul [ class "items" ] (List.map (\n -> li [] [ text (String.fromInt n) ]) [ 1, 2, 3 ])
        , button [ onClick (Add 1) ] [ text "add" ]
        ]


{-| The suite under test: six tests that pass, four that fail, counting the todo, and one skipped.
-}
suite : Test
suite =
    describe "suite"
        [ describe "unit"
            [ test "passes" (\_ -> Expect.equal (List.sum [ 1, 2, 3 ]) 6)
            , test "fails" (\_ -> Expect.equal (String.toUpper "abc") "ABD")
            , Test.todo "write this"
            , Test.skip (test "skipped" (\_ -> Expect.fail "never runs"))
            ]
        , describe "fuzz"
            [ fuzz (Fuzz.list Fuzz.int) "reverse twice" (\xs -> Expect.equal xs (List.reverse (List.reverse xs)))
            , fuzz2 Fuzz.int Fuzz.int "max is at least both" (\a b -> Expect.all [ Expect.atLeast a, Expect.atLeast b ] (max a b))
            , fuzz Fuzz.string "fails on a long string" (\s -> Expect.atMost 2 (String.length s))
            ]
        , describe "html"
            [ test "count items" (\_ -> Query.fromHtml view |> Query.findAll [ Selector.tag "li" ] |> Query.count (Expect.equal 3))
            , test "has class" (\_ -> Query.fromHtml view |> Query.find [ Selector.class "items" ] |> Query.has [ Selector.text "2" ])
            , test "click" (\_ -> Query.fromHtml view |> Query.find [ Selector.tag "button" ] |> Event.simulate Event.click |> Event.expect (Add 1))
            , test "missing" (\_ -> Query.fromHtml view |> Query.find [ Selector.tag "table" ] |> Query.has [])
            ]
        ]


{-| Runs one runner and returns its labels joined by " / " and whether all its expectations passed.
-}
outcome : Test.Runner.Runner -> ( String, Bool )
outcome runner =
    ( String.join " / " (List.reverse runner.labels)
    , List.all (\e -> Test.Runner.getFailureReason e == Nothing) (runner.run ())
    )


{-| Runs the suite and logs the kind of runners it gave, the outcome of each, and the numbers that
passed and failed.
-}
summary : () -> ()
summary _ =
    let
        ( kind, runners ) =
            case Test.Runner.fromTest 100 (Random.initialSeed 42) suite of
                Test.Runner.Plain rs ->
                    ( "plain", rs )

                Test.Runner.Only rs ->
                    ( "only", rs )

                Test.Runner.Skipping rs ->
                    ( "skipping", rs )

                Test.Runner.Invalid m ->
                    ( "invalid " ++ m, [] )

        outcomes =
            List.map outcome runners

        passed =
            List.length (List.filter Tuple.second outcomes)

        _ =
            Debug.log "runners" kind

        _ =
            Debug.log "outcomes" outcomes
    in
    Debug.log "totals" ( passed, List.length outcomes - passed ) |> always ()


main : Program () () ()
main =
    TestRunnerHelp.worker
        (\_ ->
            let
                _ =
                    TestRunnerHelp.report True suite
            in
            summary ()
        )
