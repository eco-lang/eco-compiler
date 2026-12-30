port module A exposing (main)
import B
import C
import Platform

port out : String -> Cmd msg

main : Program () Int ()
main =
    Platform.worker
        { init = \_ -> ( 0, out (String.join "," (List.concatMap (\f -> f 7) [ B.x, C.y ])) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
