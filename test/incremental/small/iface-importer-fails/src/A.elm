module A exposing (main)

import B
import Html


main : Html.Html msg
main =
    Html.text (Debug.toString ( B.f 3, B.f 4 ))
