port module P exposing (main)

import A
import B
import Platform


port out : String -> Cmd msg


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.concat (A.shout [ "a", "b" ] ++ B.names (B.rows n) ++ List.map (B.getter n) (B.rows 1) ++ List.map String.fromInt (B.indexes (B.rows (A.count 4))))) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
