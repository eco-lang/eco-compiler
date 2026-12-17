module MarkdownBuildsTest exposing (main)

{-| `Markdown.toHtml` and `toHtmlWith` link and run on every runner
(plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, test 7): the program builds markdown nodes with
each option set inside a `Platform.worker` and logs how many it built. Nothing is serialised, because the
node is a widget on JavaScript and a tree natively and on the JVM (M8); the output is recorded from stock
Elm.
-}

-- CHECK: built: 6
-- CHECK-NEXT: done: True

import Html exposing (Html)
import Html.Attributes exposing (class)
import Markdown


source : String
source =
    "# Title\n\nSome *text* with `code`, a [link](http://example.com) and \"quotes\" -- here...\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\n- one\n- ~~two~~\n"


optionSets : List Markdown.Options
optionSets =
    [ Markdown.defaultOptions
    , { githubFlavored = Just { tables = True, breaks = True }, defaultHighlighting = Just "elm", sanitize = True, smartypants = True }
    , { githubFlavored = Nothing, defaultHighlighting = Nothing, sanitize = False, smartypants = False }
    , { githubFlavored = Just { tables = False, breaks = True }, defaultHighlighting = Nothing, sanitize = False, smartypants = True }
    ]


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


report : ()
report =
    let
        _ =
            Debug.log "built" (List.length nodes)

        _ =
            Debug.log "done" True
    in
    ()
