module MarkdownAttributesTest exposing (main)

{-| `Markdown.toHtml` gives its node a `div`, and the attributes the caller passes belong on that
`div`. Natively and on the JVM the node is built by a kernel of eco's own, which could lose or
misplace them.

The checks are serialised nodes. A class, an id, a plain attribute and a style are written on the
`div`; the event handler in the list is not written; and the opening tag equals that of `Html.div`
with the same attributes. `Html.map` around the node leaves the attributes as they are. An empty
text without attributes gives a bare `div`, and a node inside other Html is written in its place.

-}

-- SKIP-JS: markdown renders through marked inside a virtual-dom widget on the JS target, and Html.Dom serialises a widget as an empty div
-- CHECK: facts: <div class="md" id="doc" data-x="1" style="color:red;"><h1 id="hi">Hi</h1>\n</div>|
-- CHECK-NEXT: same opening tag as Html.div: True
-- CHECK-NEXT: mapped: <div class="md" id="doc" data-x="1" style="color:red;"><p><em>m</em></p>\n</div>|
-- CHECK-NEXT: no attributes, empty source: <div></div>|
-- CHECK-NEXT: nested: <section><div class="a"><p>x</p>\n</div>after</section>|
-- EXIT: 0

import Html exposing (Html)
import Html.Attributes exposing (attribute, class, id, style)
import Html.Dom as Dom
import Html.Events exposing (onClick)
import Markdown
import Platform
import Stream
import System


{-| The messages of the nodes. None is ever sent.
-}
type Msg
    = Clicked
    | Wrapped Msg


{-| The attributes under test, one of them an event handler.
-}
facts : List (Html.Attribute Msg)
facts =
    [ class "md", id "doc", attribute "data-x" "1", style "color" "red", onClick Clicked ]


{-| Returns the serialised node with each newline written as `\n`, and a bar to show where it
ends.
-}
show : Html msg -> String
show html =
    String.replace "\n" "\\n" (Dom.htmlToString html) ++ "|"


{-| Returns the serialised node up to its first `>`.
-}
openingTag : Html msg -> String
openingTag html =
    Dom.htmlToString html
        |> String.split ">"
        |> List.head
        |> Maybe.withDefault ""


{-| The lines of output, one for each check.
-}
lines : List String
lines =
    [ "facts: " ++ show (Markdown.toHtml facts "# Hi")
    , "same opening tag as Html.div: "
        ++ (if openingTag (Markdown.toHtml facts "x") == openingTag (Html.div facts []) then
                "True"

            else
                "False"
           )
    , "mapped: " ++ show (Html.map Wrapped (Markdown.toHtml facts "*m*"))
    , "no attributes, empty source: " ++ show (Markdown.toHtml [] "")
    , "nested: " ++ show (Html.section [] [ Markdown.toHtml [ class "a" ] "x", Html.text "after" ])
    ]


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env -> Stream.logLine (String.join "\n" lines) env.stdout)
