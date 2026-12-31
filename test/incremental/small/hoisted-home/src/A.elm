module A exposing (main)

import Array
import Dict
import Json.Encode as E
import Platform
import U1
import U2


type Msg
    = Nop


main : Program () Int Msg
main =
    Platform.worker
        { init = \_ -> ( String.length (go 3), cmds 4 )
        , update = \_ m -> ( m + 1, cmds m )
        , subscriptions = \_ -> Sub.none
        }


cmds : Int -> Cmd Msg
cmds n =
    Cmd.batch [  ]


go : Int -> String
go n =
    U1.all n ++ U2.all n
