port module A exposing (main)

import T
import Make
import Take
import Pass
import Far
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.fromInt (Take.total (Pass.drop 1 (Make.many n [])) 0)
    , String.fromInt (Take.total [ Pass.pick n (T.Circle "abc") (T.Square "abcd") ] 0)
    , String.fromInt (Far.go n 0)
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
