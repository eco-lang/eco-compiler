module TestHtmlQueryTest exposing (main)

{-| `Test.Html.Query` reads an `Html` value through the kernel `Elm.Kernel.HtmlAsJson.toJson`. If
the kernel lost or misplaced a child, an attribute or a style, queries would give wrong answers
without any error.

The queries run over one tree, `view`, which holds text, attributes, styles, properties, repeated
`class` values that must be joined, svg nodes with a namespace, and nodes made by `Html.map`,
`Html.Lazy.lazy` and `Html.Keyed`. Some queries fail on purpose. Their messages print the whole tree
as `Test.Html` renders it, so the facts and children that rendering shows are compared line by line.
An Int property is not among them: `Test.Html` cannot select by one, and the failure of
`int property` is that of an invalid selector. The last test checks the error for a node that has
both a `class` attribute and a `className` property.

-}

-- CHECK: query / classes joined: ["pass"]
-- CHECK: query / id property: ["pass"]
-- CHECK: query / style: ["pass"]
-- CHECK: query / attribute: ["pass"]
-- CHECK: query / text: ["pass"]
-- CHECK: query / value property: ["pass"]
-- CHECK: query / checked property: ["pass"]
-- CHECK: query / int property: ["fail: <U+25BC> Query.fromHtml\n\n    <div class=\"a b\" style=\"color:red;margin:0;\" data-x=\"1\" id=\"main\">\n        hello\n        <input type=\"checkbox\" value=\"v\" checked>\n        <button class=\"c1 c2\">\n            go\n        </button>\n        <span id=\"item-3\">\n            item 3\n        </span>\n        <ul id=\"keyed\">\n            <li>\n                one\n            </li>\n            <li class=\"two\">\n                two\n            </li>\n        </ul>\n        <svg width=\"10\">\n            <circle r=\"4\">\n            </circle>\n        </svg>\n        <div style=\"color:green;\">\n            last style wins\n        </div>\n    </div>\n\n\n<U+25BC> Query.find [ tag \"input\" ]\n\n    1)  <input type=\"checkbox\" value=\"v\" checked>\n\n\n<U+25BC> Query.has [ invalid ]\n\n<U+2717> has invalid reason Custom"]
-- CHECK: query / mapped button: ["pass"]
-- CHECK: query / lazy: ["pass"]
-- CHECK: query / keyed count: ["pass"]
-- CHECK: query / keyed child: ["pass"]
-- CHECK: query / keyed children: ["pass"]
-- CHECK: query / svg: ["pass"]
-- CHECK: query / svg child: ["pass"]
-- CHECK: query / later style replaces: ["pass"]
-- CHECK: query / all text: ["pass"]
-- CHECK: query / contains: ["pass"]
-- CHECK: query / missing text fails: ["fail: <U+25BC> Query.fromHtml\n\n    <div class=\"a b\" style=\"color:red;margin:0;\" data-x=\"1\" id=\"main\">\n        hello\n        <input type=\"checkbox\" value=\"v\" checked>\n        <button class=\"c1 c2\">\n            go\n        </button>\n        <span id=\"item-3\">\n            item 3\n        </span>\n        <ul id=\"keyed\">\n            <li>\n                one\n            </li>\n            <li class=\"two\">\n                two\n            </li>\n        </ul>\n        <svg width=\"10\">\n            <circle r=\"4\">\n            </circle>\n        </svg>\n        <div style=\"color:green;\">\n            last style wins\n        </div>\n    </div>\n\n\n<U+25BC> Query.has [ text \"nope\" ]\n\n<U+2717> has text \"nope\" reason Custom"]
-- CHECK: query / missing find fails: ["fail: <U+25BC> Query.fromHtml\n\n    <div class=\"a b\" style=\"color:red;margin:0;\" data-x=\"1\" id=\"main\">\n        hello\n        <input type=\"checkbox\" value=\"v\" checked>\n        <button class=\"c1 c2\">\n            go\n        </button>\n        <span id=\"item-3\">\n            item 3\n        </span>\n        <ul id=\"keyed\">\n            <li>\n                one\n            </li>\n            <li class=\"two\">\n                two\n            </li>\n        </ul>\n        <svg width=\"10\">\n            <circle r=\"4\">\n            </circle>\n        </svg>\n        <div style=\"color:green;\">\n            last style wins\n        </div>\n    </div>\n\n\n<U+25BC> Query.find [ tag \"table\" ]\n\n0 matches found for this query.\n\n\n<U+2717> Query.find always expects to find 1 element, but it found 0 instead. reason Custom"]
-- CHECK: query / hasNot fails: ["fail: <U+25BC> Query.fromHtml\n\n    <div class=\"a b\" style=\"color:red;margin:0;\" data-x=\"1\" id=\"main\">\n        hello\n        <input type=\"checkbox\" value=\"v\" checked>\n        <button class=\"c1 c2\">\n            go\n        </button>\n        <span id=\"item-3\">\n            item 3\n        </span>\n        <ul id=\"keyed\">\n            <li>\n                one\n            </li>\n            <li class=\"two\">\n                two\n            </li>\n        </ul>\n        <svg width=\"10\">\n            <circle r=\"4\">\n            </circle>\n        </svg>\n        <div style=\"color:green;\">\n            last style wins\n        </div>\n    </div>\n\n\n<U+25BC> Query.find [ tag \"input\" ]\n\n    1)  <input type=\"checkbox\" value=\"v\" checked>\n\n\n<U+25BC> Query.hasNot [ attribute \"type\" \"checkbox\" ]\n\n<U+2717> has not attribute \"type\" \"checkbox\" reason Custom"]
-- CHECK: query / class vs className: ["fail: <U+25BC> Query.fromHtml\n\n    Found the `class` attribute and the `className` property used in the same HTML node. This would result in unspecified behaviour, and elm-test wouldn't be able to reliably query for classnames. Please only use one of the two. reason Custom"]

import Expect
import Html exposing (Html, button, div, input, li, span, text)
import Html.Attributes exposing (attribute, checked, class, id, style, type_, value)
import Html.Events exposing (onClick)
import Html.Keyed
import Html.Lazy
import Json.Encode as Encode
import Test exposing (Test, describe, test)
import Test.Html.Query as Query
import Test.Html.Selector as Selector
import TestRunnerHelp
import VirtualDom


{-| The messages of `view`. No test simulates an event.
-}
type Msg
    = Click
    | Wrap Msg


{-| The XML namespace of svg elements.
-}
svgNs : String
svgNs =
    "http://www.w3.org/2000/svg"


{-| Returns a `span` with the id `item-n`. `view` calls it through `Html.Lazy.lazy`.
-}
viewItem : Int -> Html Msg
viewItem n =
    span [ id ("item-" ++ String.fromInt n) ] [ text ("item " ++ String.fromInt n) ]


{-| The tree under test.

The outer `div` has two `class` properties and the button two `class` attributes, and each pair must
be joined. The last `div` sets `color` twice, and the later value must win.

-}
view : Html Msg
view =
    div [ class "a", class "b", id "main", style "color" "red", style "margin" "0", attribute "data-x" "1" ]
        [ text "hello"
        , input [ value "v", checked True, type_ "checkbox", Html.Attributes.property "tabIndex" (Encode.int 3) ] []
        , Html.map Wrap (button [ onClick Click, attribute "class" "c1", attribute "class" "c2" ] [ text "go" ])
        , Html.Lazy.lazy viewItem 3
        , Html.Keyed.ul [ id "keyed" ] [ ( "k1", li [] [ text "one" ] ), ( "k2", li [ class "two" ] [ text "two" ] ) ]
        , VirtualDom.nodeNS svgNs "svg" [ VirtualDom.attribute "width" "10" ] [ VirtualDom.nodeNS svgNs "circle" [ VirtualDom.attribute "r" "4" ] [] ]
        , div [ style "color" "blue", style "color" "green" ] [ text "last style wins" ]
        ]


{-| The root of `view`, as a query.
-}
query : Query.Single Msg
query =
    Query.fromHtml view


{-| The query tests. The five whose names are `int property`, `class vs className` or end in `fails`
fail on purpose.
-}
suite : Test
suite =
    describe "query"
        [ test "classes joined" (\_ -> query |> Query.has [ Selector.classes [ "a", "b" ] ])
        , test "id property" (\_ -> query |> Query.has [ Selector.id "main" ])
        , test "style" (\_ -> query |> Query.has [ Selector.style "color" "red" ])
        , test "attribute" (\_ -> query |> Query.has [ Selector.attribute (attribute "data-x" "1") ])
        , test "text" (\_ -> query |> Query.has [ Selector.text "hello" ])
        , test "value property" (\_ -> query |> Query.find [ Selector.tag "input" ] |> Query.has [ Selector.attribute (value "v") ])
        , test "checked property" (\_ -> query |> Query.find [ Selector.tag "input" ] |> Query.has [ Selector.checked True ])
        , test "int property" (\_ -> query |> Query.find [ Selector.tag "input" ] |> Query.has [ Selector.attribute (Html.Attributes.property "tabIndex" (Encode.int 3)) ])
        , test "mapped button" (\_ -> query |> Query.find [ Selector.tag "button" ] |> Query.has [ Selector.text "go", Selector.classes [ "c1", "c2" ] ])
        , test "lazy" (\_ -> query |> Query.find [ Selector.id "item-3" ] |> Query.has [ Selector.text "item 3" ])
        , test "keyed count" (\_ -> query |> Query.findAll [ Selector.tag "li" ] |> Query.count (Expect.equal 2))
        , test "keyed child" (\_ -> query |> Query.find [ Selector.class "two" ] |> Query.has [ Selector.text "two" ])
        , test "keyed children" (\_ -> query |> Query.find [ Selector.id "keyed" ] |> Query.children [] |> Query.count (Expect.equal 2))
        , test "svg" (\_ -> query |> Query.find [ Selector.tag "svg" ] |> Query.has [ Selector.attribute (VirtualDom.attribute "width" "10") ])
        , test "svg child" (\_ -> query |> Query.findAll [ Selector.tag "circle" ] |> Query.count (Expect.equal 1))
        , test "later style replaces" (\_ -> query |> Query.find [ Selector.containing [ Selector.text "last style wins" ], Selector.tag "div" ] |> Query.has [ Selector.style "color" "green" ])
        , test "all text" (\_ -> query |> Query.findAll [ Selector.tag "span" ] |> Query.first |> Query.has [ Selector.text "item 3" ])
        , test "contains" (\_ -> query |> Query.contains [ li [] [ text "one" ] ])
        , test "missing text fails" (\_ -> query |> Query.has [ Selector.text "nope" ])
        , test "missing find fails" (\_ -> query |> Query.find [ Selector.tag "table" ] |> Query.has [])
        , test "hasNot fails" (\_ -> query |> Query.find [ Selector.tag "input" ] |> Query.hasNot [ Selector.attribute (type_ "checkbox") ])
        , test "class vs className" (\_ -> Query.fromHtml (div [ class "x", attribute "class" "y" ] []) |> Query.has [ Selector.class "x" ])
        ]


main : Program () () ()
main =
    TestRunnerHelp.worker (\_ -> TestRunnerHelp.report False suite)
