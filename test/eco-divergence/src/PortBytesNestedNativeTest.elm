port module PortBytesNestedNativeTest exposing (main)

{-| `Bytes` nested inside another port payload type (a record field, a list, a
`Maybe`) goes out and comes back unchanged.

Native ports pass values in the heap's own layout (plans/native-port-values.md),
so `Bytes` may sit anywhere in a payload; before, a native port carried JSON text
and rejected this payload with a PORT ERROR. The harness echo
(test/ElmE2ETestBase.hpp `installPortEchoBounce` under the JIT,
test/aot_port_host.cpp under AOT) feeds every `echoOut` payload back into
`echoIn`; the two ports have the same type, so the value is kept and sent back
as it is.

-}

-- DIVERGENCE: Elm 0.19.1 rejects any Bytes port; eco's JS target encodes nested Bytes with its own codec
-- CHECK: PortBytesNestedNativeTest sent: 3
-- CHECK: PortBytesNestedNativeTest got: ("frames",[[1,2],[],[254,255,0]],Just [9])

import Bytes exposing (Bytes)
import Bytes.Decode as Decode
import Bytes.Encode as Encode
import Platform


type alias Frames =
    { label : String
    , chunks : List Bytes
    , trailer : Maybe Bytes
    }


port echoOut : Frames -> Cmd msg


port echoIn : (Frames -> msg) -> Sub msg


type Msg
    = Got Frames


bytesOf : List Int -> Bytes
bytesOf ns =
    Encode.encode (Encode.sequence (List.map Encode.unsignedInt8 ns))


{-| The bytes as a list of unsigned 8-bit values.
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


frames : Frames
frames =
    { label = "frames"
    , chunks = [ bytesOf [ 1, 2 ], bytesOf [], bytesOf [ 254, 255, 0 ] ]
    , trailer = Just (bytesOf [ 9 ])
    }


init : () -> ( (), Cmd Msg )
init _ =
    let
        _ =
            Debug.log "PortBytesNestedNativeTest sent" (List.length frames.chunks)
    in
    ( (), echoOut frames )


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
