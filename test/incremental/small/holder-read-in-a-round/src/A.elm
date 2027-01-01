port module A exposing (main)

import M
import Platform


port out : Int -> Cmd msg


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (M.apply (\x -> x * n) n + M.run n) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
