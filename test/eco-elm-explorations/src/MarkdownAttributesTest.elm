module MarkdownAttributesTest exposing (main)

{-| The caller's attributes go on the markdown node's outer `div` as given
(plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, M1), as the package's JavaScript kernel puts
them on its widget's `div`: a class, an id, a style and a plain attribute are written; an event handler
is kept as a fact but never written; `Html.map` around the node changes nothing printed; the node nests
inside other Html. The `div`'s opening tag equals that of `Html.div` with the same attributes.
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


type Msg
    = Clicked
    | Wrapped Msg


facts : List (Html.Attribute Msg)
facts =
    [ class "md", id "doc", attribute "data-x" "1", style "color" "red", onClick Clicked ]


show : Html msg -> String
show html =
    String.replace "\n" "\\n" (Dom.htmlToString html) ++ "|"


openingTag : Html msg -> String
openingTag html =
    Dom.htmlToString html
        |> String.split ">"
        |> List.head
        |> Maybe.withDefault ""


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
