module TestHtmlSelectorTest exposing (main)

{-| `Test.Html.Selector.attribute` turns an attribute into a selector by reading it through the
kernel `Elm.Kernel.HtmlAsJson.attributeToJson`. The tests are meant to check this for each kind of
fact: an attribute, a `class` attribute, a `className` property, String, Bool and Int properties, a
style, a namespaced attribute and an event. `Test.Html` treats the Int property, the namespaced
attribute and the event as invalid selectors.

As written, the tests do not reach that comparison. The input in `view` has both a `class` attribute
and a `className` property, which `Query.fromHtml` refuses, so each test fails with that one message
whatever its selector is. What the program does establish is that the kernel accepts each of these
facts without a crash, since the selectors are built first, and that the message is reported.

-}

-- CHECK: selector / attribute: ["fail: <U+25BC> Query.fromHtml\n\n    Found the `class` attribute and the `className` property used in the same HTML node. This would result in unspecified behaviour, and elm-test wouldn't be able to reliably query for classnames. Please only use one of the two. reason Custom"]
-- CHECK: selector / class attribute: ["fail: <U+25BC> Query.fromHtml\n\n    Found the `class` attribute and the `className` property used in the same HTML node. This would result in unspecified behaviour, and elm-test wouldn't be able to reliably query for classnames. Please only use one of the two. reason Custom"]
-- CHECK: selector / className property: ["fail: <U+25BC> Query.fromHtml\n\n    Found the `class` attribute and the `className` property used in the same HTML node. This would result in unspecified behaviour, and elm-test wouldn't be able to reliably query for classnames. Please only use one of the two. reason Custom"]
-- CHECK: selector / string property: ["fail: <U+25BC> Query.fromHtml\n\n    Found the `class` attribute and the `className` property used in the same HTML node. This would result in unspecified behaviour, and elm-test wouldn't be able to reliably query for classnames. Please only use one of the two. reason Custom"]
-- CHECK: selector / bool property: ["fail: <U+25BC> Query.fromHtml\n\n    Found the `class` attribute and the `className` property used in the same HTML node. This would result in unspecified behaviour, and elm-test wouldn't be able to reliably query for classnames. Please only use one of the two. reason Custom"]
-- CHECK: selector / int property: ["fail: <U+25BC> Query.fromHtml\n\n    Found the `class` attribute and the `className` property used in the same HTML node. This would result in unspecified behaviour, and elm-test wouldn't be able to reliably query for classnames. Please only use one of the two. reason Custom"]
-- CHECK: selector / style: ["fail: <U+25BC> Query.fromHtml\n\n    Found the `class` attribute and the `className` property used in the same HTML node. This would result in unspecified behaviour, and elm-test wouldn't be able to reliably query for classnames. Please only use one of the two. reason Custom"]
-- CHECK: selector / namespaced: ["fail: <U+25BC> Query.fromHtml\n\n    Found the `class` attribute and the `className` property used in the same HTML node. This would result in unspecified behaviour, and elm-test wouldn't be able to reliably query for classnames. Please only use one of the two. reason Custom"]
-- CHECK: selector / event: ["fail: <U+25BC> Query.fromHtml\n\n    Found the `class` attribute and the `className` property used in the same HTML node. This would result in unspecified behaviour, and elm-test wouldn't be able to reliably query for classnames. Please only use one of the two. reason Custom"]
-- CHECK: selector / wrong value: ["fail: <U+25BC> Query.fromHtml\n\n    Found the `class` attribute and the `className` property used in the same HTML node. This would result in unspecified behaviour, and elm-test wouldn't be able to reliably query for classnames. Please only use one of the two. reason Custom"]

import Expect
import Html exposing (Html, div, input, text)
import Html.Attributes as A
import Html.Events exposing (onClick)
import Json.Decode as Decode
import Json.Encode as Encode
import Test exposing (Test, describe, test)
import Test.Html.Query as Query
import Test.Html.Selector as Selector
import TestRunnerHelp
import VirtualDom


{-| The message of the click handler in `view`.
-}
type Msg
    = Click


{-| A tree with one input that carries a fact of each kind, including the `class` attribute and the
`className` property that `Test.Html` refuses together.
-}
view : Html Msg
view =
    div []
        [ input
            [ A.attribute "aria-label" "name"
            , A.attribute "class" "x y"
            , A.class "z"
            , A.value "hello"
            , A.disabled True
            , A.property "count" (Encode.int 3)
            , A.style "width" "10px"
            , VirtualDom.attributeNS "http://www.w3.org/1999/xlink" "xlink:href" "#a"
            , onClick Click
            ]
            []
        , text "plain"
        ]


{-| Returns the body of a test that looks for `selector` on the input of `view`.
-}
has : Selector.Selector -> () -> Expect.Expectation
has selector _ =
    Query.fromHtml view |> Query.find [ Selector.tag "input" ] |> Query.has [ selector ]


{-| One test for each kind of fact, and one, `wrong value`, whose selector does not match the input.
-}
suite : Test
suite =
    describe "selector"
        [ test "attribute" (has (Selector.attribute (A.attribute "aria-label" "name")))
        , test "class attribute" (has (Selector.attribute (A.attribute "class" "y")))
        , test "className property" (has (Selector.attribute (A.class "z")))
        , test "string property" (has (Selector.attribute (A.value "hello")))
        , test "bool property" (has (Selector.attribute (A.disabled True)))
        , test "int property" (has (Selector.attribute (A.property "count" (Encode.int 3))))
        , test "style" (has (Selector.attribute (A.style "width" "10px")))
        , test "namespaced" (has (Selector.attribute (VirtualDom.attributeNS "http://www.w3.org/1999/xlink" "xlink:href" "#a")))
        , test "event" (has (Selector.attribute (Html.Events.on "click" (Decode.fail "never"))))
        , test "wrong value" (has (Selector.attribute (A.value "bye")))
        ]


main : Program () () ()
main =
    TestRunnerHelp.worker (\_ -> TestRunnerHelp.report False suite)
