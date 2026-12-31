port module A exposing (main)

import Bas
import Show
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ Bas.go n, Show.go (Bas.make n) ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
