module TestHtmlEventMixedMsgTest exposing (main)

{-| `Test.Html.Event` in a program whose events carry both an Int message and a
custom-type message under `Html.map`, as a real test suite can mix them
(plans/eco-0.3.0-elm-explorations-05-test-kernels.md, Implementation notes).
In `Test.Html.Internal.Inert.taggedEventDecoder` the tagger's argument type is
free (`taggerFunction : Tagger -> (a -> msg)` fabricates it), and eco gives the
custom-message site the tagger lambda specialised with an Int parameter: the
JVM casts the `Click` constant to Long, native code asserts in
spliceArgsForSaturatedCall. A compiler defect, not a kernel one; JS passes.
-}

-- XFAIL-NATIVE: eco specialises the tagger lambda of Inert.taggedEventDecoder (free argument type) with an Int parameter at the custom-message site, so spliceArgsForSaturatedCall asserts (and the Int message is boxed across taggerFunction, see TestHtmlEventPrimitiveMsgTest). plans/eco-0.3.0-elm-explorations-05-test-kernels.md, Implementation notes
-- SKIP-JVM: known compiler defect (the JVM runner has no XFAIL directive): eco specialises the tagger lambda of Inert.taggedEventDecoder with an Int parameter at the custom-message site, and the JVM fails with ClassCastException NullCons -> Long. plans/eco-0.3.0-elm-explorations-05-test-kernels.md, Implementation notes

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
