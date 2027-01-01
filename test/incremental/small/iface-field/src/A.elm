module A exposing (main)

import C
import Html


main : Html.Html msg
main =
    Html.text (Debug.toString (C.twice 3))
