module A exposing (main)

import Html exposing (text)
import Run


k a _ =
    a


s bf uf x =
    bf x (uf x)


b f g y =
    s (k s) k f g y


inc x =
    x + 1


double x =
    x * 2


main =
    text (String.fromInt (b double inc 4) ++ "," ++ String.fromInt (Run.run s inc 4 0))
