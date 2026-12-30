module ParsUse exposing (results)

import Parser
import Pars


results : Int -> List String
results n =
    [ case Parser.run Pars.expr ("2*3+" ++ String.fromInt n) of
        Ok e ->
            String.fromInt (Pars.eval e)

        Err _ ->
            "error"
    ]
