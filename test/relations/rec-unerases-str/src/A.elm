port module A exposing (main)

import Box exposing (Box(..))
import Make
import Pass
import Rose
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ case Make.up n (Pass.pick n (Box "q") (Box "q")) of
        Box x ->
            x
    , String.fromInt (Rose.size n 0)
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
