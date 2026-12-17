module TestHtmlEventMapPrimitiveHandlerTest exposing (main)

{-| `Test.Html.Event` with `Html.map` of an Int-producing function over a
`stopPropagationOn` (tuple) handler and over a `custom` (record) handler
(plans/eco-0.3.0-elm-exp-issue-fixes.md F5, the D2 analysis's B4). The handler's
decoder builds `( Int, Bool )` and `{ message : Int, ... }` with the Int unboxed;
`Test.Html.Internal.Inert.mapHandler` maps them at its erased message type, as
`Tuple.mapFirst` and a record lambda that read the message slot as a pointer.
`Html.Attributes.map` over the same handlers goes through the HtmlAsJson kernel
and works (TestHtmlEventPrimitiveMsgTest). Natively the tuple case is a SIGSEGV
and the record case (alone) an assertion in spliceArgsForSaturatedCall, which
gets the raw Int as a pointer; on the JVM both are a `ClassCastException` (shape
classes `Tuple2JO` and `RecordJO2`, the readers expect `Tuple2OO` and
`RecordO3`); JS passes. Its fix, forwarding `mapHandler` to the kernel's
kind-aware mapping, is not part of F5 (D2).
-}

-- XFAIL-NATIVE: B4, a native and JVM divergence (design_docs/elm-divergence.md): Test.Html.Internal.Inert.mapHandler maps a tuple or record handler at its erased message type (Tuple.mapFirst at tuple2:v:v, the Custom record lambda at record:3:v:v:v), and compiled readers use the static layout only (HEAP_046, MONO_029), so the Int message stored unboxed is read as a pointer (SIGSEGV; the record case alone asserts in spliceArgsForSaturatedCall). JS passes. plans/eco-0.3.0-elm-exp-issue-fixes.md F5

-- SKIP-JVM: B4, as natively (design_docs/elm-divergence.md): Inert.mapHandler's Tuple.mapFirst at the erased message type casts the handler's tuple, built at (Int, Bool) as a Tuple2JO, to Tuple2OO, and the record lambda a RecordJO2 to RecordO3 (ClassCastException); the JVM runner has no XFAIL directive. plans/eco-0.3.0-elm-exp-issue-fixes.md F5

-- CHECK: map primitive handler / Html.map over a stopPropagationOn tuple: ["pass"]
-- CHECK: map primitive handler / Html.map over a custom record: ["pass"]

import Expect
import Html exposing (Html, button, div)
import Html.Events exposing (stopPropagationOn)
import Json.Decode as Decode
import Test exposing (Test, describe, test)
import Test.Html.Event as Event
import Test.Html.Query as Query
import Test.Html.Selector as Selector
import TestRunnerHelp


single : Html msg -> Query.Single msg
single html =
    Query.fromHtml (div [] [ html ]) |> Query.find [ Selector.tag "button" ]


suite : Test
suite =
    describe "map primitive handler"
        [ test "Html.map over a stopPropagationOn tuple"
            (\_ ->
                single (Html.map (\n -> n + 1) (button [ stopPropagationOn "click" (Decode.succeed ( 41, True )) ] []))
                    |> Event.simulate Event.click
                    |> Expect.all [ Event.expect 42, Event.expectStopPropagation ]
            )
        , test "Html.map over a custom record"
            (\_ ->
                single (Html.map (\n -> n * 2) (button [ Html.Events.custom "click" (Decode.succeed { message = 21, stopPropagation = True, preventDefault = False }) ] []))
                    |> Event.simulate Event.click
                    |> Expect.all [ Event.expect 42, Event.expectStopPropagation ]
            )
        ]


main : Program () () ()
main =
    TestRunnerHelp.worker (\_ -> TestRunnerHelp.report False suite)
