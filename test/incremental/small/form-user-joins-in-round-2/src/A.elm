module A exposing (main)

import B
import C
import Html
import T


main =
    Html.text (String.fromInt (B.differ (T.make 1) (T.make 2) [ T.make 3 ] + C.grow [ 1, 2, 3 ] 0))
