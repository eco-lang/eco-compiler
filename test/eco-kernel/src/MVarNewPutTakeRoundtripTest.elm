module MVarNewPutTakeRoundtripTest exposing (main)

{-| The basic life of an MVar: `Eco.MVar.new` makes one, `put` fills it with the Int 424242 and
`take` empties it.

The CHECK line asserts that the Int taken equals the one put; a failed task gives -1 instead, which
does not. The `BOXES` line allows no boxed Int, Float or Char.

-}

-- BOXES: 0
-- CHECK: MVarNewPutTakeRoundtripTest: True

import Bytes exposing (Endianness(..))
import Bytes.Decode as BD
import Bytes.Encode as BE
import Eco.MVar as MV
import Platform
import Task


{-| Carries the Int taken from the MVar, or -1 when the task failed.
-}
type Msg
    = Got Int


{-| The Int that arrived, or `Nothing` before it does.
-}
type alias Model =
    Maybe Int


{-| Encodes an Int in four bytes. `put` asks for an encoder and does not use it.
-}
intEnc : Int -> BE.Encoder
intEnc n =
    BE.signedInt32 BE n


{-| A decoder for what `intEnc` writes. `take` asks for a decoder and does not use it.
-}
intDec : BD.Decoder Int
intDec =
    BD.signedInt32 BE


{-| Starts the round trip and reports its result as `Got`.
-}
init : () -> ( Model, Cmd Msg )
init _ =
    let
        task =
            MV.new
                |> Task.andThen
                    (\m ->
                        MV.put intEnc m 424242
                            |> Task.andThen (\_ -> MV.take intDec m)
                    )
    in
    ( Nothing, Task.perform Got (task |> Task.onError (\_ -> Task.succeed -1)) )


{-| Logs whether the Int that arrived is the one that was put.
-}
update : Msg -> Model -> ( Model, Cmd Msg )
update msg _ =
    case msg of
        Got v ->
            let
                ok =
                    v == 424242

                _ =
                    Debug.log "MVarNewPutTakeRoundtripTest" ok
            in
            ( Just v, Cmd.none )


main : Program () Model Msg
main =
    Platform.worker
        { init = init
        , update = update
        , subscriptions = \_ -> Sub.none
        }
