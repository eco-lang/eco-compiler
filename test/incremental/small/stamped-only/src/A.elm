port module A exposing (main)

import Err
import Lib
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.concat (List.map (Result.map (\s -> s) >> Result.withDefault "none") (Lib.each Err.join (\( s, k ) -> s ++ String.fromInt k) [ ( "a", Ok n ), ( "b", Err n ) ]))
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
