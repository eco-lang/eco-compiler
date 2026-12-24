module MsgErasedWrapperTaskTest exposing (main)

{-| Messages of a type that only wraps a Float reach `update` without being boxed.

`Msg` has one constructor with one field, so the compiler represents an `Add` as its Float alone.
One command makes such messages with `Task.perform Add`, and the other maps the Int message of an
inner `Task.perform` into one. The CHECK lines expect 1.5, 4 and their sum. The `BOXES`
line allows no boxed Int, Float or Char in the run.

-}

-- BOXES: 0
-- CHECK-DAG: add: 1.5
-- CHECK-DAG: add: 4
-- CHECK: sum: 5.5

import Platform
import Task


{-| An amount to add to the model.
-}
type Msg
    = Add Float


main : Program () Float Msg
main =
    Platform.worker
        { init =
            \_ ->
                ( 0
                , Cmd.batch
                    [ Task.perform Add (Task.succeed 1.5)
                    , Cmd.map (\n -> Add (toFloat n)) (Task.perform identity (Task.succeed 4))
                    ]
                )
        , update =
            \(Add f) sum ->
                let
                    _ =
                        Debug.log "add" f

                    next =
                        sum + f

                    _ =
                        if next == 5.5 then
                            Debug.log "sum" next

                        else
                            next
                in
                ( next, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
