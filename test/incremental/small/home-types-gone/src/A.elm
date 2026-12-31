module A exposing (main)

import B
import C
import Html


main =
    Html.text (String.fromInt (C.go 3 + B.keep 4))
