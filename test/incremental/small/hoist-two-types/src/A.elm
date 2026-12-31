port module A exposing (main)

import H
import Platform


port out : String -> Cmd msg


results : Int -> List Int
results n =
    [ H.f n
    , H.g n
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (List.map String.fromInt (results n))) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
