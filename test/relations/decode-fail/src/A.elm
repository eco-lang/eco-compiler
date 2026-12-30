module A exposing (main)

import Bytes.Encode as E
import Far
import Look
import Platform


main : Program () Int ()
main =
    Platform.worker
        { init = \_ -> ( Look.look 9 0 + Far.parse (E.encode (E.sequence [ E.unsignedInt8 1, E.unsignedInt8 4, E.string "q" ])), Cmd.none )
        , update = \_ n -> ( n, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
