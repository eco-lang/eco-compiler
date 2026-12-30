module TestHtmlEventMixedMsgTest exposing (main)

{-| `Test.Html.Event` in a program whose events carry both an Int message and a custom-type
message under `Html.map`, as a real test suite can mix them.

The package gets the mapping function out of an `Html.map` node with
`taggerFunction : Tagger -> (a -> msg)`, whose `a` nothing determines. The Int use must not settle
`a` for the whole program: the custom-type message would then be handled as an Int, which is a
failed cast on the JVM and a failed assertion natively. Nor may the Int be boxed on its way through
`taggerFunction`.

-}

-- CHECK: mixed message / custom message: ["pass"]
-- CHECK: mixed message / Int message: ["pass"]

import Html exposing (Html, button, div)
import Html.Events exposing (onClick)
import Test exposing (Test, describe, test)
import Test.Html.Event as Event
import Test.Html.Query as Query
import Test.Html.Selector as Selector
import TestRunnerHelp


{-| The custom-type message. `Wrap` is the function given to `Html.map`.
-}
type Msg
    = Click
    | Wrap Msg


{-| Finds the one button in `html`, which the tests then click.
-}
single : Html msg -> Query.Single msg
single html =
    Query.fromHtml (div [] [ html ]) |> Query.find [ Selector.tag "button" ]


{-| One test for each kind of message.
-}
suite : Test
suite =
    describe "mixed message"
        [ test "custom message" (\_ -> single (Html.map Wrap (button [ onClick Click ] [])) |> Event.simulate Event.click |> Event.expect (Wrap Click))
        , test "Int message" (\_ -> single (Html.map (\n -> n + 1) (button [ onClick 41 ] [])) |> Event.simulate Event.click |> Event.expect 42)
        ]


main : Program () () ()
main =
    TestRunnerHelp.worker (\_ -> TestRunnerHelp.report False suite)
