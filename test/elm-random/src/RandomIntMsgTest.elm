module RandomIntMsgTest exposing (main)

{-| `Random.generate` in a program whose message type is Int itself, which the
runtime passes on as a raw number, also through `Cmd.map`.
-}

-- CHECK: got: 3
-- CHECK: got: 5

import Platform
import Random


first : Int
first =
    3


second : Int
second =
    4


main : Program () Int Int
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
                    Cmd.map (\n -> n + 1) (Random.generate identity (Random.constant second))

                  else
                    Cmd.none
                )
        , subscriptions = \_ -> Sub.none
        }
