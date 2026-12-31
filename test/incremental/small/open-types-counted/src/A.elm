port module A exposing (main)

import Top
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ show (Top.top n)
    ]


show : ( Int, Bool, Int ) -> String
show ( a, b, c ) =
    String.join " "
        [ String.fromInt a
        , if b then
            "yes"

          else
            "no"
        , String.fromInt c
        ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
