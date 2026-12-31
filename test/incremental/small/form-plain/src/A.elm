module A exposing (main)

import B
import Html


main =
    Html.text (String.fromInt (B.count (B.keep [ [] ])))
