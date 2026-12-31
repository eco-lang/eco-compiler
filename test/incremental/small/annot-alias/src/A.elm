port module A exposing (main)

import N
import Platform
import U


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.join "/" (U.show [ "ab", String.fromInt n ]), String.fromInt (U.count (String.fromInt n)), String.fromInt (List.length (N.chars (String.fromInt n))) ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
