port module A exposing (main)

import Q
import Other
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ Q.run n, Other.show n (Other.make n) ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
