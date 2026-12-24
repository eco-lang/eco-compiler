module TestHtmlEventPrimitiveMsgTest exposing (main)

{-| `Test.Html.Event` with an Int message under `Html.map`, and with Int and Float messages under
`Html.Attributes.map`. No message here has a custom type; `TestHtmlEventMixedMsgTest` has both
sorts in one program.

Under `Html.Attributes.map` the HtmlAsJson kernel maps the message inside the handler's tuple or
record, and must pass it on as the raw number it is.

Under `Html.map` the mapping function comes from `Test.Html.Internal.Inert.taggerFunction`, whose
type leaves the argument open. Natively and on the JVM the compiler makes that call the mapping
function itself (`Compiler.IR.Kernel.Abi.coercionKernels`). A lambda wrapped around it would take
a boxed argument, and the Json kernel would have to box the Int to apply it, which the native
runtime refuses by aborting.

-}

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


{-| Finds the one button in `html`, which the tests then click.
-}
single : Html msg -> Query.Single msg
single html =
    Query.fromHtml (div [] [ html ]) |> Query.find [ Selector.tag "button" ]


{-| One test of `Html.map` over `onClick`, then `Html.Attributes.map` over tuple and record
handlers.
-}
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
