module C exposing (show, twice)

import B
import P


show : P.Text -> String
show (P.Text s) =
    s


twice : String -> String
twice s =
    String.concat (List.map (B.fromChars >> show) [ s, s ])
