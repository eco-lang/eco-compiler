module A exposing (main)

import Html
import M
import T0
import T1
import T2
import T3


main : Html.Html msg
main =
    Html.text (String.fromInt (M.emp (T3.S (T2.S (T1.S T0.N))) 3 + M.emp T3.N 4))
