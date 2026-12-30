port module MsgIntSubMapTest exposing (main)

{-| A program whose message type is `Int` can use `Sub.map` over an incoming port without boxing an
Int. The runtime combines the function given to `Sub.map` with the port's own tagger, and an Int
must cross from one to the other, and on to `update`, as a raw number.

The test harness sends what goes out on `echoOut` back in on `echoIn`. The program sends 3 twice,
and each arrives doubled. The `BOXES` line allows no boxed number.

-}

-- BOXES: 0
-- CHECK: got: 6
-- CHECK: got: 6

import Platform


{-| Sends an Int to the harness, which returns it on `echoIn`.
-}
port echoOut : Int -> Cmd msg


{-| Receives the Ints sent on `echoOut`.
-}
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
