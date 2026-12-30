module HtmlTests exposing (suite)

{-| `Test.Html.Query`, `Test.Html.Selector` and `Test.Html.Event`, passing and failing. The kernel
code behind them has a version for each backend, and each must give the outcomes elm-test-rs gives.

The messages are of a custom type. Int and Float messages are tested by
`TestHtmlEventPrimitiveMsgTest` in test/elm-explorations.

-}

import Expect
import Html exposing (Html, button, div, input, li, span, text, ul)
import Html.Attributes exposing (class, id, value)
import Html.Events exposing (onClick, onInput)
import Test exposing (Test, describe, test)
import Test.Html.Event as Event
import Test.Html.Query as Query
import Test.Html.Selector as Selector


{-| The messages of `view`. `Typed` carries the text of the input event.
-}
type Msg
    = Clicked
    | Typed String


{-| The page under test: three list items, the second of class `picked`, a button, an input, and a
span whose text has characters that HTML escapes.
-}
view : Html Msg
view =
    div [ id "root", class "page" ]
        [ ul [ class "items" ] [ li [] [ text "one" ], li [ class "picked" ] [ text "two" ], li [] [ text "three" ] ]
        , button [ onClick Clicked ] [ text "Go" ]
        , input [ onInput Typed, value "x" ] []
        , span [] [ text "a <b> & 'c'" ]
        ]


{-| Queries, selectors and simulated events on `view`. Three query tests and two event tests fail.
-}
suite : Test
suite =
    describe "Html"
        [ describe "Query"
            [ test "finds the picked item" (\_ -> Query.fromHtml view |> Query.find [ Selector.class "picked" ] |> Query.has [ Selector.text "two" ])
            , test "counts the items" (\_ -> Query.fromHtml view |> Query.findAll [ Selector.tag "li" ] |> Query.count (Expect.equal 3))
            , test "has no table" (\_ -> Query.fromHtml view |> Query.hasNot [ Selector.tag "table" ])
            , test "fails to find a missing class" (\_ -> Query.fromHtml view |> Query.find [ Selector.class "missing" ] |> Query.has [ Selector.text "x" ])
            , test "fails on the count" (\_ -> Query.fromHtml view |> Query.findAll [ Selector.tag "li" ] |> Query.count (Expect.equal 4))
            , test "fails on escaped text" (\_ -> Query.fromHtml view |> Query.find [ Selector.tag "span" ] |> Query.has [ Selector.text "a <b> & 'd'" ])
            ]
        , describe "Selector"
            [ test "all of" (\_ -> Query.fromHtml view |> Query.has [ Selector.id "root", Selector.classes [ "page" ] ])
            , test "attribute" (\_ -> Query.fromHtml view |> Query.find [ Selector.tag "input" ] |> Query.has [ Selector.attribute (value "x") ])
            , test "containing" (\_ -> Query.fromHtml view |> Query.findAll [ Selector.tag "li", Selector.containing [ Selector.text "three" ] ] |> Query.count (Expect.equal 1))
            ]
        , describe "Event"
            [ test "click" (\_ -> Query.fromHtml view |> Query.find [ Selector.tag "button" ] |> Event.simulate Event.click |> Event.expect Clicked)
            , test "input" (\_ -> Query.fromHtml view |> Query.find [ Selector.tag "input" ] |> Event.simulate (Event.input "cats") |> Event.expect (Typed "cats"))
            , test "wrong message" (\_ -> Query.fromHtml view |> Query.find [ Selector.tag "button" ] |> Event.simulate Event.click |> Event.expect (Typed "no"))
            , test "no handler" (\_ -> Query.fromHtml view |> Query.find [ Selector.tag "span" ] |> Event.simulate Event.click |> Event.expect Clicked)
            ]
        ]
