port module P exposing (main)

import A
import Platform


port out : String -> Cmd msg


main : Program Int Int ()
main =
    Platform.worker
        { init =
            \n ->
                case A.run 25 n of
                    ( s, r ) ->
                        ( n, out (String.fromInt s ++ " " ++ String.fromInt r) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
