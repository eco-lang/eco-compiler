port module A exposing (main)

import M
import Platform


port inp : (Int -> msg) -> Sub msg


port out : Int -> Cmd msg


main : Program () Int Int
main =
    Platform.worker
        { init = \_ -> ( M.plus 1 (M.twice 2), out 0 )
        , update = \m n -> ( m + n, out (M.twice m) )
        , subscriptions = \_ -> inp identity
        }
