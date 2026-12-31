module A exposing (main)

import T1m exposing (..)
import Uopt
import Uhash
import Ulist
import Udynback
import Platform


res : Int -> List String
res x =
    [ (case Uopt.u (mk1 x) x of
        Nothing -> "no"
        Just y -> Debug.toString y)
    , (if Uhash.u (mk1 x) 2 == Uhash.u (mk1 1) 1 then "h" else "g")
    , Debug.toString (List.reverse (Ulist.u x))
    , Udynback.u (mk1 x)
    ]


main : Program () () ()
main =
    Platform.worker
        { init = \_ ->
            let
                _ =
                    Debug.log "R" (List.concatMap res [ 0, 1, 2, 5 ])
            in
            ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
