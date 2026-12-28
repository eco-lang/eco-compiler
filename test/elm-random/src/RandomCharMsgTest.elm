module RandomCharMsgTest exposing (main)

{-| `Random.generate` in a program whose message type is Char itself, which the
runtime passes on as a raw number, also through `Cmd.map`.
-}

-- CHECK: got: 'a'
-- CHECK: got: 'B'

import Platform
import Random


first : Char
first =
    'a'


second : Char
second =
    'b'


main : Program () Int Char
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
                    Cmd.map (\n -> Char.toUpper n) (Random.generate identity (Random.constant second))

                  else
                    Cmd.none
                )
        , subscriptions = \_ -> Sub.none
        }
