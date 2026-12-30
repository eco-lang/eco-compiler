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

It is entry B4 of `design_docs/elm-divergence.md`, and F5 of
`plans/eco-0.3.0-elm-exp-issue-fixes.md`. Compiled readers use the static layout only (`HEAP_046`,
`MONO_029`). The test fails natively and on the JVM until this is fixed.

-}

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
