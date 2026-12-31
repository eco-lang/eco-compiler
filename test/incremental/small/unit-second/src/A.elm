module A exposing (main)

import F
import Html


main =
    Html.text (String.fromInt (F.f0 3))
