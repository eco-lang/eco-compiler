module MarkdownBuildsTest exposing (main)

{-| `Markdown.toHtml` and `Markdown.toHtmlWith` link and run on every runner.

The program builds six markdown nodes inside a `Platform.worker`, over four option sets and an
empty source, and logs how many it built. The nodes themselves are not checked: a node is a widget
on JavaScript and an ordinary tree natively and on the JVM, so there is no common text to compare.
The expected output is stock Elm's.

-}

-- CHECK: built: 6
-- CHECK-NEXT: done: True

import Html exposing (Html)
import Html.Attributes exposing (class)
import Markdown


{-| A document with a heading, emphasis, code, a link, quotes and dashes, a table, a list and a
strikethrough.
-}
source : String
source =
    "# Title\n\nSome *text* with `code`, a [link](http://example.com) and \"quotes\" -- here...\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\n- one\n- ~~two~~\n"


{-| The default options and three others, which between them give each option more than one value.
-}
optionSets : List Markdown.Options
optionSets =
    [ Markdown.defaultOptions
    , { githubFlavored = Just { tables = True, breaks = True }, defaultHighlighting = Just "elm", sanitize = True, smartypants = True }
    , { githubFlavored = Nothing, defaultHighlighting = Nothing, sanitize = False, smartypants = False }
    , { githubFlavored = Just { tables = False, breaks = True }, defaultHighlighting = Nothing, sanitize = False, smartypants = True }
    ]


{-| Six nodes: `toHtml` on `source` and on an empty String, then `source` under each option set.
-}
nodes : List (Html msg)
nodes =
    Markdown.toHtml [ class "md" ] source
        :: Markdown.toHtml [] ""
        :: List.map (\opts -> Markdown.toHtmlWith opts [] source) optionSets


main : Program () () ()
main =
    Platform.worker
        { init = \_ -> ( report, Cmd.none )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }


{-| Logs the number of nodes built.
-}
report : ()
report =
    let
        _ =
            Debug.log "built" (List.length nodes)

        _ =
            Debug.log "done" True
    in
    ()
