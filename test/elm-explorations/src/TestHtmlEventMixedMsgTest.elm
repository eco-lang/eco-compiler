module TestHtmlEventMixedMsgTest exposing (main)

{-| `Test.Html.Event` in a program whose events carry both an Int message and a
custom-type message under `Html.map`, as a real test suite can mix them
(plans/eco-0.3.0-elm-explorations-05-test-kernels.md, Implementation notes).
In `Test.Html.Internal.Inert.taggedEventDecoder` the tagger's argument type is
free (`taggerFunction : Tagger -> (a -> msg)` fabricates it). Until
plans/eco-0.3.0-elm-exp-issue-fixes.md F4 the solver engine gave the
custom-message site the tagger lambda specialised with an Int parameter (the
Int use made `taggerFunction`'s `a` a `number` for the whole run): the JVM cast
the `Click` constant to Long, native code asserted in
spliceArgsForSaturatedCall. After F4 the JVM and JS passed, and natively the Int
message was still boxed across `taggerFunction`; F5 made `taggerFunction` a
coercion kernel (MONO_037's exception), and the test passes natively too.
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


type Msg
    = Click
    | Wrap Msg


single : Html msg -> Query.Single msg
single html =
    Query.fromHtml (div [] [ html ]) |> Query.find [ Selector.tag "button" ]


suite : Test
suite =
    describe "mixed message"
        [ test "custom message" (\_ -> single (Html.map Wrap (button [ onClick Click ] [])) |> Event.simulate Event.click |> Event.expect (Wrap Click))
        , test "Int message" (\_ -> single (Html.map (\n -> n + 1) (button [ onClick 41 ] [])) |> Event.simulate Event.click |> Event.expect 42)
        ]


main : Program () () ()
main =
    TestRunnerHelp.worker (\_ -> TestRunnerHelp.report False suite)
