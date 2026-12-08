module MsgErasedWrapperTaskTest exposing (main)

{-| An erased one-field message wrapper of a Float (plans/primitive-boxing-zero.md §3): `type Msg = Add
Float` is erased, so `Task.perform Add` makes raw Float messages, and `Cmd.map` of an inner `Task.perform`
whose messages are Ints maps them into it. Each message reaches `update` raw. Nothing is boxed.

-}

-- BOXES: 0
-- CHECK-DAG: add: 1.5
-- CHECK-DAG: add: 4
-- CHECK: sum: 5.5

import Platform
import Task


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
