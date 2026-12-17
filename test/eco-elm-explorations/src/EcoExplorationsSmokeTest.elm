module EcoExplorationsSmokeTest exposing (main)

{-| The eco-elm-explorations project is wired: eco/system and eco/experimental
are local packages beside the five elm-explorations packages, a
`System.simpleProgram` writes to stdout, and `Html.Dom.htmlToString` serialises
an Html node.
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
