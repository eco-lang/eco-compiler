port module A exposing (main)

import C
import D
import P
import Platform


port out : String -> Cmd msg


main : Program () Int ()
main =
    Platform.worker
        { init = \_ -> ( 0, out (C.show (D.go "x") ++ C.twice "y") )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
