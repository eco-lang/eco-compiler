module MarkdownLargeTest exposing (main)

{-| A large document makes the native and JVM markdown kernels build a large tree, where a fault
in how they keep it could lose or damage nodes that a short text would not. The text is meant to be
large enough for the garbage collector to run while the tree is built.

The text is made of 3,000 pieces of eight kinds: headings, paragraphs with inline markup, short
lists, quotes, code, tables, and quotes and lists nested up to 30 deep. The program prints the
length of the serialised output, a hash of it and how it starts, and the same numbers are expected
natively and on the JVM.

The depth is no more than 30 to stay below a limit of commonmark-java, the parser on the JVM. It
opens no further block inside about 100 open ones, and each level of a list takes two.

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


{-| The options of the test, with tables and typographic punctuation on.
-}
options : Markdown.Options
options =
    { githubFlavored = Just { tables = True, breaks = False }
    , defaultHighlighting = Nothing
    , sanitize = True
    , smartypants = True
    }


{-| Returns piece `i` of the text. Its kind follows from `i` modulo 8, and the depth of a nested
one from `i` modulo 30.
-}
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


{-| Returns a hash of the text that depends on each character and its place.
-}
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
