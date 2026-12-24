port module PortBytesNestedNativeTest exposing (main)

{-| `Bytes` inside other payload types, here a list and a `Maybe` in a record, go out through a
port and come back. On the typed path (native and JVM output) a port carries the Elm value itself,
so `Bytes` may be nested in a payload; a fault in how such a payload is kept or sent back would
show as lost or altered bytes.

The test harness sends each `echoOut` payload back into `echoIn`. The two ports have the same
type, so the value is not converted on the way. The CHECK lines fix the contents of every chunk,
an empty one among them, and of the trailer.

-}

-- DIVERGENCE: Elm 0.19.1 rejects any Bytes port; eco's JS target encodes nested Bytes with its own codec
-- CHECK: PortBytesNestedNativeTest sent: 3
-- CHECK: PortBytesNestedNativeTest got: ("frames",[[1,2],[],[254,255,0]],Just [9])

import Bytes exposing (Bytes)
import Bytes.Decode as Decode
import Bytes.Encode as Encode
import Platform


{-| The payload: `Bytes` in a list and in a `Maybe`, beside a plain `String`.
-}
type alias Frames =
    { label : String
    , chunks : List Bytes
    , trailer : Maybe Bytes
    }


{-| Sends a payload to the harness, which sends it back on `echoIn`.
-}
port echoOut : Frames -> Cmd msg


{-| Receives the payloads sent on `echoOut`.
-}
port echoIn : (Frames -> msg) -> Sub msg


{-| A payload that has come back.
-}
type Msg
    = Got Frames


{-| Encodes each number as one unsigned byte.
-}
bytesOf : List Int -> Bytes
bytesOf ns =
    Encode.encode (Encode.sequence (List.map Encode.unsignedInt8 ns))


{-| Returns the bytes as a list of unsigned 8-bit values.
-}
toList : Bytes -> List Int
toList bytes =
    let
        step ( n, acc ) =
            if n <= 0 then
                Decode.succeed (Decode.Done (List.reverse acc))

            else
                Decode.map (\b -> Decode.Loop ( n - 1, b :: acc )) Decode.unsignedInt8
    in
    Decode.decode (Decode.loop ( Bytes.width bytes, [] ) step) bytes
        |> Maybe.withDefault []


{-| The payload sent: chunks of two, zero and three bytes, and a one-byte trailer.
-}
frames : Frames
frames =
    { label = "frames"
    , chunks = [ bytesOf [ 1, 2 ], bytesOf [], bytesOf [ 254, 255, 0 ] ]
    , trailer = Just (bytesOf [ 9 ])
    }


{-| Logs the number of chunks and sends `frames`.
-}
init : () -> ( (), Cmd Msg )
init _ =
    let
        _ =
            Debug.log "PortBytesNestedNativeTest sent" (List.length frames.chunks)
    in
    ( (), echoOut frames )


{-| Logs the payload that came back, with its `Bytes` as lists of numbers.
-}
update : Msg -> () -> ( (), Cmd Msg )
update msg model =
    case msg of
        Got got ->
            let
                _ =
                    Debug.log "PortBytesNestedNativeTest got"
                        ( got.label, List.map toList got.chunks, Maybe.map toList got.trailer )
            in
            ( model, Cmd.none )


main : Program () () Msg
main =
    Platform.worker
        { init = init
        , update = update
        , subscriptions = \_ -> echoIn Got
        }
