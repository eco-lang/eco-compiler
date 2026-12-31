port module A exposing (main)

import B
import C
import P
import Platform


port out : String -> Cmd msg


main : Program () Int ()
main =
    Platform.worker
        { init = \_ -> ( 0, out (C.show (B.fromChars "x") ++ C.twice "y") )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
