module A exposing (main)

import Html
import M
import T0
import T1


main : Html.Html msg
main =
    Html.text (String.fromInt (M.emp (T1.S T0.N) 3 + M.emp T1.N 4))
