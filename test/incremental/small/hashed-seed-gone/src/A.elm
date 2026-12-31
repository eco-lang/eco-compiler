port module A exposing (main)

import G
import Hash
import Platform
import X
import Z


port out : String -> Cmd msg


results : Int -> List String
results n =
    String.fromInt (Z.z n)
        :: List.map
            (\h ->
                case Hash.value h of
                    G.P a bs ->
                        String.fromInt (a + List.sum bs)
            )
            (X.x n (pair n))


pair : Int -> ( Int, Int )
pair n =
    if n > 1000 then
        pair (n - 1)

    else
        ( n, n + 1 )


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
