port module A exposing (main)

import Look
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ Look.name (Look.find n [ "a", "b" ]) n ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
