module B exposing (wrap)

import C


wrap : String -> String
wrap s =
    C.mark s
