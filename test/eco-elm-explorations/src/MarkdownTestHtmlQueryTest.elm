module MarkdownTestHtmlQueryTest exposing (main)

{-| `Test.Html.Query` sees the rendered markdown natively and on the JVM
(plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, M8): the node is an ordinary virtual-dom tree,
so `Elm.Kernel.HtmlAsJson.toJson` hands its elements, attributes and texts to the queries. On JavaScript
the node is the package's widget, which `Test.Html` sees only as the widget.
-}

-- SKIP-JS: markdown is a virtual-dom widget on the JS target; Test.Html sees only the widget there (M8)
-- CHECK: root class: pass
-- CHECK-NEXT: heading: pass
-- CHECK-NEXT: emphasis: pass
-- CHECK-NEXT: one link: pass
-- CHECK-NEXT: list items: pass
-- CHECK-NEXT: no table: pass
-- CHECK-NEXT: missing text: fail
-- EXIT: 0

import Expect exposing (Expectation)
import Html exposing (Html)
import Html.Attributes exposing (class)
import Markdown
import Platform
import Stream
import System
import Test.Html.Query as Query
import Test.Html.Selector as Selector
import Test.Runner


view : Html msg
view =
    Markdown.toHtml [ class "md" ] "# Hi\n\nSome *em* and a [link](/u \"t\").\n\n- one\n- two\n"


query : Query.Single msg
query =
    Query.fromHtml view


checks : List ( String, Expectation )
checks =
    [ ( "root class", query |> Query.has [ Selector.class "md" ] )
    , ( "heading", query |> Query.find [ Selector.tag "h1" ] |> Query.has [ Selector.id "hi", Selector.text "Hi" ] )
    , ( "emphasis", query |> Query.find [ Selector.tag "em" ] |> Query.has [ Selector.text "em" ] )
    , ( "one link", query |> Query.findAll [ Selector.tag "a" ] |> Query.each (Query.has [ Selector.attribute (Html.Attributes.href "/u"), Selector.attribute (Html.Attributes.title "t") ]) )
    , ( "list items", query |> Query.findAll [ Selector.tag "li" ] |> Query.count (Expect.equal 2) )
    , ( "no table", query |> Query.hasNot [ Selector.tag "table" ] )
    , ( "missing text", query |> Query.has [ Selector.text "absent" ] )
    ]


outcome : ( String, Expectation ) -> String
outcome ( label, expectation ) =
    label
        ++ ": "
        ++ (case Test.Runner.getFailureReason expectation of
                Nothing ->
                    "pass"

                Just _ ->
                    "fail"
           )


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env -> Stream.logLine (String.join "\n" (List.map outcome checks)) env.stdout)
