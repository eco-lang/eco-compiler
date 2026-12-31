module A exposing (main)

import B
import Html


main =
    Html.text (Debug.toString (B.outer 3))
