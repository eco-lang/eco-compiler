module TestHtmlEventMsgKindsTest exposing (main)

{-| `Test.Html.Event` with Float and Char messages under `Html.map` (a Float result is compared
as a String: `Event.expect` refuses Floats), and nested
`Html.map` chains whose message changes kind on the way out (Int -> String ->
custom, Int -> Float -> Int, Char -> Int), in one program with a custom-type
message (plans/eco-0.3.0-elm-exp-issue-fixes.md F5). Each tagger is applied by
the Json kernel to the message in its own kind: `Test.Html.Internal.Inert`'s
`taggerFunction` is a coercion kernel (MONO_037's exception), so the closure
`Json.Decode.map` gets is the tagger itself, whatever static type the
monomorphizer gave the tagger's argument.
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


type Msg
    = Got String
    | Click


single : Html msg -> Query.Single msg
single html =
    Query.fromHtml (div [] [ html ]) |> Query.find [ Selector.tag "button" ]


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
