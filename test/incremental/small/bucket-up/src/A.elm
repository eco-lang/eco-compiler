port module A exposing (main)

import Platform
import U
import W


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ U.u n, W.w n ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
