module TestHtmlEventTest exposing (main)

{-| `Test.Html.Event` finds the handler of a simulated event by reading an `Html` value through the
kernels `toJson`, `eventHandler` and `taggerFunction` of `Elm.Kernel.HtmlAsJson`. A fault there
could lose a handler, or give a test the wrong message, in programs that test their events.

The tests simulate events on a button or an input and check the message, and for some handlers
whether propagation and the default action are stopped. They cover `onClick`, `onInput`, a custom
`on`, the three other handler kinds, and messages mapped by `Html.map` (whose taggers the decoder
in `Test.Html` applies) and by `Html.Attributes.map` (whose taggers are already in the handler that
the kernel hands over). The last three tests fail on purpose, and their messages are checked:
an element without a handler, a wrong message, and an event that the element does not listen for.

The messages are of a custom type. Int and Float messages are in `TestHtmlEventPrimitiveMsgTest`.

-}

-- CHECK: event / click: ["pass"]
-- CHECK: event / input: ["pass"]
-- CHECK: event / custom on: ["pass"]
-- CHECK: event / stopPropagation: ["pass"]
-- CHECK: event / preventDefault: ["pass"]
-- CHECK: event / custom handler: ["pass"]
-- CHECK: event / Html.map: ["pass"]
-- CHECK: event / nested Html.map: ["pass"]
-- CHECK: event / Attributes.map normal: ["pass"]
-- CHECK: event / Attributes.map twice: ["pass"]
-- CHECK: event / Attributes.map stopPropagation: ["pass"]
-- CHECK: event / Attributes.map preventDefault: ["pass"]
-- CHECK: event / Attributes.map custom: ["pass"]
-- CHECK: event / Attributes.map under Html.map: ["pass"]
-- CHECK: event / toResult: ["pass"]
-- CHECK: event / no handler: ["fail: Expect.equal reason Equality \"\\\"\\\"\" \"\\\"Err Event.expectEvent: I found a node, but it does not listen fo\\\"\""]
-- CHECK: event / wrong message fails: ["fail: <U+25BC> Query.fromHtml\n\n    <div>\n        <button>\n        </button>\n    </div>\n\n\n<U+25BC> Query.find [ tag \"button\" ]\n\n    1)  <button>\n        </button>\n\n\n<U+25BC> Event.expectEvent: Expected the msg <U+001B>[32mWrap Click<U+001B>[39m from the event <U+001B>[31m(\"click\",<internals>)<U+001B>[39m but could not find the event.\n\nExpect.equal reason Custom"]
-- CHECK: event / decoder failure: ["fail: <U+25BC> Query.fromHtml\n\n    <input>\n\n\n<U+25BC> \n\nEvent.expectEvent: I found a node, but it does not listen for \"click\" events like I expected it would.\n\n<input> reason Custom"]

import Expect
import Html exposing (Html, button, div, input, text)
import Html.Attributes exposing (id)
import Html.Events exposing (on, onClick, onInput, preventDefaultOn, stopPropagationOn)
import Json.Decode as Decode
import Json.Encode as Encode
import Test exposing (Test, describe, test)
import Test.Html.Event as Event
import Test.Html.Query as Query
import Test.Html.Selector as Selector
import TestRunnerHelp


{-| The messages of the handlers. `Wrap` and `Outer` are the taggers given to the two `map`
functions.
-}
type Msg
    = Click
    | Change String
    | Key String
    | Wrap Msg
    | Outer Msg


{-| Returns a query for the one button in `html`, which is put inside a `div` first.
-}
single : Html msg -> Query.Single msg
single html =
    Query.fromHtml (div [] [ html ]) |> Query.find [ Selector.tag "button" ]


{-| Returns the outcome of `Event.toResult` as text, with an error cut to its first 60 characters.
-}
resultText : Result String msg -> String
resultText r =
    case r of
        Ok m ->
            "Ok " ++ Debug.toString m

        Err e ->
            "Err " ++ String.left 60 e


{-| The event tests. Those up to `toResult` pass and the three after it fail on purpose.
-}
suite : Test
suite =
    describe "event"
        [ test "click" (\_ -> single (button [ onClick Click ] []) |> Event.simulate Event.click |> Event.expect Click)
        , test "input" (\_ -> Query.fromHtml (input [ onInput Change ] []) |> Event.simulate (Event.input "cats") |> Event.expect (Change "cats"))
        , test "custom on"
            (\_ ->
                single (button [ on "keydown" (Decode.map Key (Decode.field "key" Decode.string)) ] [])
                    |> Event.simulate (Event.custom "keydown" (Encode.object [ ( "key", Encode.string "Enter" ) ]))
                    |> Event.expect (Key "Enter")
            )
        , test "stopPropagation" (\_ -> single (button [ stopPropagationOn "click" (Decode.succeed ( Click, True )) ] []) |> Event.simulate Event.click |> Event.expectStopPropagation)
        , test "preventDefault" (\_ -> single (button [ preventDefaultOn "click" (Decode.succeed ( Click, True )) ] []) |> Event.simulate Event.click |> Event.expectPreventDefault)
        , test "custom handler"
            (\_ ->
                single (button [ Html.Events.custom "click" (Decode.succeed { message = Click, stopPropagation = True, preventDefault = False }) ] [])
                    |> Event.simulate Event.click
                    |> Expect.all [ Event.expect Click, Event.expectStopPropagation, Event.expectNotPreventDefault ]
            )
        , test "Html.map" (\_ -> single (Html.map Wrap (button [ onClick Click ] [])) |> Event.simulate Event.click |> Event.expect (Wrap Click))
        , test "nested Html.map" (\_ -> Query.fromHtml (Html.map Outer (div [] [ Html.map Wrap (button [ onClick Click ] []) ])) |> Query.find [ Selector.tag "button" ] |> Event.simulate Event.click |> Event.expect (Outer (Wrap Click)))
        , test "Attributes.map normal" (\_ -> single (button [ Html.Attributes.map Wrap (onClick Click) ] []) |> Event.simulate Event.click |> Event.expect (Wrap Click))
        , test "Attributes.map twice" (\_ -> single (button [ Html.Attributes.map Outer (Html.Attributes.map Wrap (onClick Click)) ] []) |> Event.simulate Event.click |> Event.expect (Outer (Wrap Click)))
        , test "Attributes.map stopPropagation"
            (\_ ->
                single (button [ Html.Attributes.map Wrap (stopPropagationOn "click" (Decode.succeed ( Click, True ))) ] [])
                    |> Event.simulate Event.click
                    |> Expect.all [ Event.expect (Wrap Click), Event.expectStopPropagation ]
            )
        , test "Attributes.map preventDefault"
            (\_ ->
                single (button [ Html.Attributes.map Wrap (preventDefaultOn "click" (Decode.succeed ( Click, False ))) ] [])
                    |> Event.simulate Event.click
                    |> Expect.all [ Event.expect (Wrap Click), Event.expectNotPreventDefault ]
            )
        , test "Attributes.map custom"
            (\_ ->
                single (button [ Html.Attributes.map Wrap (Html.Events.custom "click" (Decode.succeed { message = Click, stopPropagation = False, preventDefault = True })) ] [])
                    |> Event.simulate Event.click
                    |> Expect.all [ Event.expect (Wrap Click), Event.expectPreventDefault, Event.expectNotStopPropagation ]
            )
        , test "Attributes.map under Html.map" (\_ -> single (Html.map Outer (button [ Html.Attributes.map Wrap (onClick Click) ] [])) |> Event.simulate Event.click |> Event.expect (Outer (Wrap Click)))
        , test "toResult" (\_ -> single (button [ onClick Click ] []) |> Event.simulate Event.click |> Event.toResult |> resultText |> Expect.equal "Ok Click")
        , test "no handler" (\_ -> single (button [ id "b" ] [ text "x" ]) |> Event.simulate Event.click |> Event.toResult |> resultText |> Expect.equal "")
        , test "wrong message fails" (\_ -> single (button [ onClick Click ] []) |> Event.simulate Event.click |> Event.expect (Wrap Click))
        , test "decoder failure" (\_ -> Query.fromHtml (input [ onInput Change ] []) |> Event.simulate Event.click |> Event.expect (Change "x"))
        ]


main : Program () () ()
main =
    TestRunnerHelp.worker (\_ -> TestRunnerHelp.report False suite)
