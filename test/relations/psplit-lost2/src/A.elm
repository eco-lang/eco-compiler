port module A exposing (main)

import X
import Z
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    String.fromInt (Z.z n) :: List.map (\( a, b ) -> String.fromInt (a + b)) (X.x n)


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
