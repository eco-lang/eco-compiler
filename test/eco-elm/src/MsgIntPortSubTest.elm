port module MsgIntPortSubTest exposing (main)

{-| An incoming port's tagger makes a raw Int message (plans/primitive-boxing-zero.md §3, PLAT_MSG_001):
the program's message type is `Int` itself (`echoIn identity`), so the message the tagger returns reaches
`update` raw, through `deliverToApp`, with no box. The model counts 3 at a time from the flags 10 to 19.

-}

-- BOXES: 0
-- FLAGS: 10
-- CHECK: model: 13
-- CHECK: model: 16
-- CHECK: model: 19

import Platform


port echoOut : Int -> Cmd msg


port echoIn : (Int -> msg) -> Sub msg


main : Program Int Int Int
main =
    Platform.worker
        { init = \flags -> ( flags, echoOut 3 )
        , update =
            \n model ->
                let
                    next =
                        model + n

                    _ =
                        Debug.log "model" next
                in
                ( next, if next < 19 then echoOut 3 else Cmd.none )
        , subscriptions = \model -> if model < 19 then echoIn identity else Sub.none
        }
