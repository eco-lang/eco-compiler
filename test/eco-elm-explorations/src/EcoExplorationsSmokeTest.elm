module EcoExplorationsSmokeTest exposing (main)

{-| A small program that tells a broken set-up of this project from a fault in what its other
programs test.

It is a `System.simpleProgram` that writes to standard output and serialises one element with
`Html.Dom.htmlToString`, so it needs the local package eco/system. The project also depends on
eco/experimental and on five elm-explorations packages, which this program does not import.

-}

-- CHECK: eco-elm-explorations: ok
-- CHECK-NEXT: html: <div>ok</div>
-- EXIT: 0

import Html
import Html.Dom as Dom
import Platform
import Stream
import System


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.logLine
                ("eco-elm-explorations: ok\nhtml: " ++ Dom.htmlToString (Html.div [] [ Html.text "ok" ]))
                env.stdout
        )
