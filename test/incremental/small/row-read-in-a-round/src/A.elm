port module A exposing (main)

import M
import N
import Platform


port out : Int -> Cmd msg


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (N.start n + N.start 4 + M.run n + List.foldl (\s acc -> s.set s.name acc) n M.settings) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
