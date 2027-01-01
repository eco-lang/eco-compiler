port module A exposing (main)

import Platform
import Use


port out : String -> Cmd msg


label : String
label =
    "first"


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (label ++ " " ++ Use.all n) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
