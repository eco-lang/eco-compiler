module MarkdownTestHtmlQueryTest exposing (main)

{-| Tests of a view use `Test.Html.Query`, which must see into rendered markdown. Natively and on
the JVM the markdown node is an ordinary tree, so its elements, attributes and texts can be
queried. On JavaScript the node is a widget, and the program is not run there.

Each line says whether an expectation passed. The program must find the class of the outer `div`,
the heading with its id, the emphasis and two list items, and no table. A search for text that is
not there must fail.

The check "one link" is meant to find the link with its `href` and `title`, but it does not show
that there is one. It checks the attributes of each link found, and `Query.each` passes when there
are no elements, so it would also pass if the link were lost.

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


{-| The markdown under test: a heading, a paragraph with emphasis and a link, and a list of two.
-}
view : Html msg
view =
    Markdown.toHtml [ class "md" ] "# Hi\n\nSome *em* and a [link](/u \"t\").\n\n- one\n- two\n"


{-| The rendered markdown, ready to be queried.
-}
query : Query.Single msg
query =
    Query.fromHtml view


{-| The expectations, each with its label. The last must fail.
-}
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


{-| Returns the label and whether the expectation passed.
-}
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
