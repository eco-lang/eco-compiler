port module A exposing (main)

import B
import Platform


port out : String -> Cmd msg


go : String -> String
go s =
    B.wrap s ++ "1"


main : Program String Int ()
main =
    Platform.worker
        { init = \s -> ( 0, out (go s ++ go (s ++ "x")) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
