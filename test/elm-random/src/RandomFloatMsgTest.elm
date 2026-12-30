module RandomFloatMsgTest exposing (main)

{-| `Random.generate` in a program whose message type is Float itself, which the
runtime passes on as a raw number, also through `Cmd.map`.
-}

-- CHECK: got: 0.5
-- CHECK: got: 2

import Platform
import Random


first : Float
first =
    0.5


second : Float
second =
    1.5


main : Program () Int Float
main =
    Platform.worker
        { init = \_ -> ( 0, Random.generate identity (Random.constant first) )
        , update =
            \msg count ->
                let
                    _ =
                        Debug.log "got" msg
                in
                ( count + 1
                , if count == 0 then
                    Cmd.map (\n -> n + 0.5) (Random.generate identity (Random.constant second))

                  else
                    Cmd.none
                )
        , subscriptions = \_ -> Sub.none
        }
