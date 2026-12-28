port module A exposing (main)

import B
import C
import D
import E
import Platform


port out : String -> Cmd msg


fns : List (Int -> Int)
fns =
    [ B.f, C.f, D.f, E.f ]


results : Int -> List String
results n =
    List.map (\g -> String.fromInt (g n)) fns


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
