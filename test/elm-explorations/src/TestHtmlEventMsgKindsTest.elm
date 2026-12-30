module TestHtmlEventMsgKindsTest exposing (main)

{-| `Test.Html.Event` with Float and Char messages under `Html.map`, and with nested `Html.map`
chains whose message changes type on the way out (Int to String to a custom type, Int to Float to
Int, Char to Int), in one program with a custom-type message.

Natively and on the JVM, Int, Float and Char are raw numbers of different kinds, so each mapping
function must get its message in the kind it takes. The package gets that function with
`Test.Html.Internal.Inert.taggerFunction`, whose type leaves the argument open. Natively and on
the JVM the compiler makes that call the mapping function itself
(`Compiler.IR.Kernel.Abi.coercionKernels`), whatever type the argument was given.

The Float result is compared as a String, because `Event.expect` refuses a Float such as 2.5.

-}

-- CHECK: message kinds / Float to Float to String: ["pass"]
-- CHECK: message kinds / Char message: ["pass"]
-- CHECK: message kinds / Int to String to custom: ["pass"]
-- CHECK: message kinds / Int to Float to Int: ["pass"]
-- CHECK: message kinds / Char to Int: ["pass"]
-- CHECK: message kinds / custom message: ["pass"]

import Html exposing (Html, button, div)
import Html.Events exposing (onClick)
import Test exposing (Test, describe, test)
import Test.Html.Event as Event
import Test.Html.Query as Query
import Test.Html.Selector as Selector
import TestRunnerHelp


{-| The custom-type message, made from a String or from nothing.
-}
type Msg
    = Got String
    | Click


{-| Finds the one button in `html`, which the tests then click.
-}
single : Html msg -> Query.Single msg
single html =
    Query.fromHtml (div [] [ html ]) |> Query.find [ Selector.tag "button" ]


{-| One test for each message type or chain of types.
-}
suite : Test
suite =
    describe "message kinds"
        [ test "Float to Float to String" (\_ -> single (Html.map String.fromFloat (Html.map (\x -> x * 2) (button [ onClick 1.25 ] []))) |> Event.simulate Event.click |> Event.expect "2.5")
        , test "Char message" (\_ -> single (Html.map Char.toUpper (button [ onClick 'q' ] [])) |> Event.simulate Event.click |> Event.expect 'Q')
        , test "Int to String to custom"
            (\_ ->
                single (Html.map Got (Html.map String.fromInt (Html.map (\n -> n + 1) (button [ onClick 41 ] []))))
                    |> Event.simulate Event.click
                    |> Event.expect (Got "42")
            )
        , test "Int to Float to Int"
            (\_ ->
                single (Html.map round (Html.map (\x -> x * 1.5) (Html.map toFloat (button [ onClick 28 ] []))))
                    |> Event.simulate Event.click
                    |> Event.expect 42
            )
        , test "Char to Int" (\_ -> single (Html.map (\n -> n - 55) (Html.map Char.toCode (button [ onClick 'a' ] []))) |> Event.simulate Event.click |> Event.expect 42)
        , test "custom message" (\_ -> single (Html.map (\_ -> Click) (button [ onClick 'z' ] [])) |> Event.simulate Event.click |> Event.expect Click)
        ]


main : Program () () ()
main =
    TestRunnerHelp.worker (\_ -> TestRunnerHelp.report False suite)
