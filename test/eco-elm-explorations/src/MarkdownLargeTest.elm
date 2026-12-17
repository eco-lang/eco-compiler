module MarkdownLargeTest exposing (main)

{-| A generated document of 3,000 blocks through `Markdown.toHtmlWith`
(plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, test 5): headings, paragraphs with inline markup,
lists, code, tables, and block quotes and lists nested up to 30 deep, so the kernel builds a large tree and
the collector runs while it does. Neither parser's nesting limit is reached at depth 30. The program prints
the output's length and a hash of it rather than the text; native and JVM print the same numbers.
-}

-- SKIP-JS: markdown renders through marked inside a virtual-dom widget on the JS target, and Html.Dom serialises a widget as an empty div
-- CHECK: blocks: 3000
-- CHECK-NEXT: length: 552759
-- CHECK-NEXT: hash: 670507140
-- CHECK-NEXT: starts: <div><h1 id="heading-0">Heading 0</h1>\n<p>Paragraph <em>1</em> with <code>code</code>, “qu
-- EXIT: 0

import Html.Dom as Dom
import Markdown
import Platform
import Stream
import System


options : Markdown.Options
options =
    { githubFlavored = Just { tables = True, breaks = False }
    , defaultHighlighting = Nothing
    , sanitize = True
    , smartypants = True
    }


block : Int -> String
block i =
    let
        n =
            String.fromInt i

        depth =
            modBy 30 i + 1
    in
    case modBy 8 i of
        0 ->
            "# Heading " ++ n ++ "\n\n"

        1 ->
            "Paragraph *" ++ n ++ "* with `code`, \"quotes\" -- and [a link](/u" ++ n ++ " \"t\").\n\n"

        2 ->
            "- item " ++ n ++ "\n- item **two**\n  1. inner\n  2. ~~struck~~\n\n"

        3 ->
            "> quote " ++ n ++ "\n> more\n\n"

        4 ->
            "```elm\nx = " ++ n ++ "\n```\n\n"

        5 ->
            "| a | b |\n|:--|--:|\n| " ++ n ++ " | <b> |\n\n"

        6 ->
            String.repeat depth "> " ++ "deep quote " ++ n ++ "\n\n"

        _ ->
            String.concat (List.map (\k -> String.repeat (2 * k) " " ++ "- level " ++ String.fromInt k ++ "\n") (List.range 0 (depth - 1)))
                ++ "\n"


hash : String -> Int
hash text =
    String.foldl (\c h -> modBy 1000000007 (h * 31 + Char.toCode c)) 7 text


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            let
                count =
                    3000

                source =
                    String.concat (List.map block (List.range 0 (count - 1)))

                html =
                    Dom.htmlToString (Markdown.toHtmlWith options [] source)
            in
            Stream.logLine
                (String.join "\n"
                    [ "blocks: " ++ String.fromInt count
                    , "length: " ++ String.fromInt (String.length html)
                    , "hash: " ++ String.fromInt (hash html)
                    , "starts: " ++ String.replace "\n" "\\n" (String.left 90 html)
                    ]
                )
                env.stdout
        )
