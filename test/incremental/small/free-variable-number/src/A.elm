module A exposing (main)

import Html
import P
import Z


main =
    Html.text (String.fromInt (P.run Z.intList "[1,2,3]"))
