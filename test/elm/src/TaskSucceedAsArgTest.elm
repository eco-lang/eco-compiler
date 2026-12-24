module TaskSucceedAsArgTest exposing (main)

{-| `Task.succeed` is passed as a function value to the polymorphic `apply`, which calls it with an
`Int`. The task it makes must deliver that number, 7, to `update` through `Task.perform`. The
program must also do so without allocating a boxed `Int`, `Float` or `Char`.
-}

-- BOXES: 0
-- CHECK: got: 7

import Platform
import Task


{-| Applies `f` to `a`. Its types are variables, so it knows nothing of `Task` or `Int`.
-}
apply : (a -> b) -> a -> b
apply f a =
    f a


{-| The delivery of the task's result.
-}
type Msg
    = Got Int


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), Task.perform Got (apply Task.succeed 7) )
        , update =
            \(Got n) m ->
                let
                    _ =
                        Debug.log "got" n
                in
                ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
