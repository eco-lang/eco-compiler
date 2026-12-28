module SystemSubTest exposing (main)

{-| The subscriptions of `System` are read by C++, also when each message is a record. -}

-- CHECK: msg: { n = 1, text = "empty" }
-- CHECK: mapped: { n = 2, text = "mapped" }

import System
import Task


type alias Msg =
    { text : String, n : Int }


main : Platform.Program System.Environment Int Msg
main =
    Platform.worker
        { init = \_ -> ( 0, Cmd.none )
        , update =
            \msg model ->
                let
                    _ =
                        Debug.log (if msg.n == 1 then "msg" else "mapped") msg
                in
                ( model + 1, Cmd.none )
        , subscriptions =
            \n ->
                if n > 1 then
                    Sub.none

                else
                    Sub.batch
                        [ System.onEmptyEventLoop { text = "empty", n = 1 }
                        , Sub.map (\s -> { text = s.text, n = 2 }) (System.onEmptyEventLoop { text = "mapped", n = 0 })
                        ]
        }
