module A exposing (main)

import C
import D
import Html
import T


main =
    Html.text (String.fromInt (D.run (T.make 1) 3 + C.grow [ 1, 2, 3 ] 0))
