port module PortDirectBuildNoCfiTest exposing (main)

{-| The program of `PortDirectBuildTest`, with the host reached through a frame that has no unwind
information. A stack walk cannot get past such a frame, so a collection during the host's direct
build would miss the Elm frames beyond it, unless the walk starts at the frame the runtime sets up
before it calls the host.

The frame is an assembly thunk in test/support/NoCfiThunk.cpp, on x86-64 Linux; elsewhere it is an
ordinary function. The host shares the name and the list of the payload, writes the payload's
bytes reversed, and adds a custom value. It runs with collections forced during the direct-builder
calls: a minor one before each allocation and after most calls, and a major one at every third of
those (`ECO_TEST_DIRECT_COLLECT=3`).

The CHECK lines fix each answer, and that a large model held across the port calls is still intact
when the last answer arrives. With `ECO_TEST_NO_HOST_BOUNDARY=1` the walk does not start at the
runtime's frame, and the test is expected to fail.

-}

-- DIVERGENCE: Elm 0.19.1 rejects Bytes port payloads; there is no host-side builder on the JS backend
-- SKIP-AOT: the thunk is part of the JIT harness only
-- SKIP-JVM: tests the native stack walk past a frame without unwind information (HEAP_096)
-- ENV: ECO_TEST_DIRECT_COLLECT=3
-- CHECK: PortDirectBuildNoCfiTest got: ("none",True,Empty)
-- CHECK: PortDirectBuildNoCfiTest got: ("small",True,Small 5)
-- CHECK: PortDirectBuildNoCfiTest got: ("large",True,Large 100000 "large 100000")
-- CHECK: PortDirectBuildNoCfiTest model intact: True

import Bytes exposing (Bytes)
import Bytes.Decode as Decode
import Bytes.Encode as Encode
import Dict exposing (Dict)
import Platform


{-| The custom value the host builds from the number of bytes: `Empty` for none, `Small` for up to
eight, `Large` with a label for more.
-}
type Size
    = Empty
    | Small Int
    | Large Int String


{-| What the program sends.
-}
type alias Out =
    { name : String, data : Bytes, items : List Int }


{-| What the host answers: `name` and `items` shared from the payload, its bytes reversed, and
their number as a `Size`.
-}
type alias In =
    { name : String, reversed : Bytes, items : List Int, size : Size }


{-| Sends a payload to the host, which answers on `directNoCfiIn`.
-}
port directNoCfiOut : Out -> Cmd msg


{-| Receives the host's answers.
-}
port directNoCfiIn : (In -> msg) -> Sub msg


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


{-| The payloads sent, with 0, 5 and 100000 bytes, one for each constructor of `Size`.
-}
payloads : List Out
payloads =
    [ { name = "none", data = bytesOf [], items = [] }
    , { name = "small", data = bytesOf [ 1, 2, 3, 4, 5 ], items = [ 7, 8 ] }
    , { name = "large", data = bytesOf (List.map (\i -> modBy 251 i) (List.range 1 100000)), items = List.range 1 1000 }
    ]


{-| A dictionary of 20000 entries, held in the model during the port calls and compared at the
end.
-}
bigModel : Dict Int String
bigModel =
    Dict.fromList (List.map (\i -> ( i, "value " ++ String.fromInt i )) (List.range 1 20000))


{-| The large value held across the port calls, and the number of answers still to come.
-}
type alias Model =
    { model : Dict Int String, left : Int }


{-| An answer from the host.
-}
type Msg
    = Got In


{-| Returns the name, whether the bytes came back reversed and the list unchanged, and the size.
-}
check : In -> ( String, Bool, Size )
check got =
    case List.filter (\p -> p.name == got.name) payloads of
        sent :: _ ->
            ( got.name, toList got.reversed == List.reverse (toList sent.data) && got.items == sent.items, got.size )

        [] ->
            ( got.name, False, got.size )


main : Program () Model Msg
main =
    Platform.worker
        { init = \_ -> ( { model = bigModel, left = List.length payloads }, Cmd.batch (List.map directNoCfiOut (List.reverse payloads)) )
        , update =
            \(Got got) m ->
                let
                    _ =
                        Debug.log "PortDirectBuildNoCfiTest got" (check got)

                    left =
                        m.left - 1

                    _ =
                        if left == 0 then
                            Debug.log "PortDirectBuildNoCfiTest model intact" (m.model == bigModel && Dict.size m.model == 20000)

                        else
                            False
                in
                ( { m | left = left }, Cmd.none )
        , subscriptions = \_ -> directNoCfiIn Got
        }
