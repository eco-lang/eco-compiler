port module A exposing (main)

import AaUp
import Mid
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ Mid.conv Char.toUpper n "abc"
    , String.fromList (List.map AaUp.up [ 'x', 'y' ])
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
