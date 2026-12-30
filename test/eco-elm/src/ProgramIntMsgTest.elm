module ProgramIntMsgTest exposing (main)

{-| A program whose message type is `Int` itself, with no wrapper, gets its messages without boxing
them. The runtime must pass a raw number from a finished task to `update`, also through `Cmd.map`.

The program performs two tasks, one giving 5 and one giving 7 that `Cmd.map` doubles. The `CHECK`
lines accept the two messages in either order and check their total. The `BOXES` line allows no
boxed number.

-}

-- BOXES: 0
-- CHECK-DAG: msg: 5
-- CHECK-DAG: msg: 14
-- CHECK: total: 19

import Platform
import Task


main : Program () Int Int
main =
    Platform.worker
        { init =
            \_ ->
                ( 0
                , Cmd.batch
                    [ Task.perform identity (Task.succeed 5)
                    , Cmd.map (\n -> n * 2) (Task.perform identity (Task.succeed 7))
                    ]
                )
        , update =
            \n total ->
                let
                    _ =
                        Debug.log "msg" n

                    next =
                        total + n

                    _ =
                        if next == 19 then
                            Debug.log "total" next

                        else
                            next
                in
                ( next, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
