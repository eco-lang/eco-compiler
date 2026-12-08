port module MsgIntSubMapTest exposing (main)

{-| `Sub.map` over an incoming port whose tagger makes a raw Int (plans/primitive-boxing-zero.md §3): the
mapped tagger, `(\n -> n * 2) << identity`, takes and returns Ints raw, and the message reaches `update` raw.
The port echoes 3, which arrives doubled, twice; nothing is boxed.

-}

-- BOXES: 0
-- CHECK: got: 6
-- CHECK: got: 6

import Platform


port echoOut : Int -> Cmd msg


port echoIn : (Int -> msg) -> Sub msg


main : Program () Int Int
main =
    Platform.worker
        { init = \_ -> ( 0, echoOut 3 )
        , update =
            \n count ->
                let
                    _ =
                        Debug.log "got" n
                in
                ( count + 1, if count + 1 < 2 then echoOut 3 else Cmd.none )
        , subscriptions = \count -> if count < 2 then Sub.map (\n -> n * 2) (echoIn identity) else Sub.none
        }
