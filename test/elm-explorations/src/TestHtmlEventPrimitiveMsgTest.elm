module TestHtmlEventPrimitiveMsgTest exposing (main)

{-| `Test.Html.Event` with Int and Float messages under `Html.map` and
`Html.Attributes.map` (plans/eco-0.3.0-elm-explorations-05-test-kernels.md,
step 5, Design 4): the kernel's tuple and record mappers pass the message in its
own kind. A program that also has a custom-type message is
`TestHtmlEventMixedMsgTest`.
-}

-- XFAIL-NATIVE: Test.Html.Internal.Inert.taggerFunction (Tagger -> (a -> msg), both variables phantom) is a polymorphic kernel with the boxed ABI (REP_ABI_001) and no _Int/_Float variants, so an Int or Float message is boxed to cross it and ECO_FORBID_PRIMITIVE_BOXES aborts (REP_BOX_002); the JVM and JS pass. plans/eco-0.3.0-elm-explorations-05-test-kernels.md, Implementation notes

-- CHECK: primitive message / Int message: ["pass"]
-- CHECK: primitive message / Int Attributes.map tuple: ["pass"]
-- CHECK: primitive message / Int Attributes.map record: ["pass"]
-- CHECK: primitive message / Float to String Attributes.map: ["pass"]

import Expect
import Html exposing (Html, button, div)
import Html.Attributes
import Html.Events exposing (onClick, stopPropagationOn)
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
    describe "primitive message"
        [ test "Int message" (\_ -> single (Html.map (\n -> n + 1) (button [ onClick 41 ] [])) |> Event.simulate Event.click |> Event.expect 42)
        , test "Int Attributes.map tuple" (\_ -> single (button [ Html.Attributes.map (\n -> n * 2) (stopPropagationOn "click" (Decode.succeed ( 21, True ))) ] []) |> Event.simulate Event.click |> Event.expect 42)
        , test "Int Attributes.map record"
            (\_ ->
                single (button [ Html.Attributes.map (\n -> n - 1) (Html.Events.custom "click" (Decode.succeed { message = 43, stopPropagation = True, preventDefault = True })) ] [])
                    |> Event.simulate Event.click
                    |> Expect.all [ Event.expect 42, Event.expectStopPropagation ]
            )
        , test "Float to String Attributes.map" (\_ -> single (button [ Html.Attributes.map String.fromFloat (stopPropagationOn "click" (Decode.succeed ( 1.5, True ))) ] []) |> Event.simulate Event.click |> Event.expect "1.5")
        ]


main : Program () () ()
main =
    TestRunnerHelp.worker (\_ -> TestRunnerHelp.report False suite)
