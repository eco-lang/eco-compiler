port module A exposing (main)

import Loop
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.fromInt (Loop.loop n (\x -> x))
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
