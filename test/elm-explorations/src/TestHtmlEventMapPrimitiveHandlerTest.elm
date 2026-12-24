module TestHtmlEventMapPrimitiveHandlerTest exposing (main)

{-| `Test.Html.Event` applies `Html.map` to a handler whose own message is an Int, when the
handler is a `stopPropagationOn` tuple or a `custom` record. This is a known failure natively and
on the JVM; it passes in JavaScript.

The handler's decoder builds `( Int, Bool )` or `{ message : Int, ... }` with the Int unboxed.
`mapHandler` in the package's `Test.Html.Internal.Inert` is compiled for a message of unknown
type, so its `Tuple.mapFirst` and its record lambda read the message slot as a pointer. Natively
the tuple case crashes with SIGSEGV and the record case, run alone, fails an assertion. On the JVM
both throw a `ClassCastException`.

`Html.Attributes.map` over the same handlers works, since the HtmlAsJson kernel does that mapping
and looks at the kind of the message (`TestHtmlEventPrimitiveMsgTest`). A fix would have
`mapHandler` use the same kernel mapping.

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


{-| Finds the one button in `html`, which the tests then click.
-}
single : Html msg -> Query.Single msg
single html =
    Query.fromHtml (div [] [ html ]) |> Query.find [ Selector.tag "button" ]


{-| One test for the tuple handler and one for the record handler, each expecting the mapped
message 42 and a stopped propagation.
-}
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
