module A exposing (main)

import B
import C
import Html


main : Html.Html msg
main =
    Html.text (C.label "f" ++ Debug.toString ( B.f 3, B.f 4 ))
