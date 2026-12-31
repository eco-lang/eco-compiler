port module A exposing (main)

import L
import M
import Platform


port out : String -> Cmd msg


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (M.name (M.P (M.bad n)) ++ M.name (M.Q (L.show [ n ])) ++ Debug.toString (L.tell "n" n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
