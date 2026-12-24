port module PortDirectBuildTest exposing (main)

{-| A host may answer a payload while it is being delivered, building the answer straight in the
Elm heap (a direct build). A collection during the build can move or free objects, so if it misses
a reference, to a value being built or to one of the program's own, that value can be corrupted.

The host, `directOut` in test/support/DirectHarness.hpp, shares the name and the list of the
payload, writes the payload's bytes reversed, and adds a custom value. On the native targets it
runs with collections forced during the direct-builder calls: a minor one before each allocation
and after most calls, and a major one at every third of those (`ECO_TEST_DIRECT_COLLECT=3`). The
JVM's host builds the same answer without forcing collections.

The CHECK lines fix each answer, and that a large model held across the port calls is still intact
when the last answer arrives.

-}

-- DIVERGENCE: Elm 0.19.1 rejects Bytes port payloads; there is no host-side builder on the JS backend
-- ENV: ECO_TEST_DIRECT_COLLECT=3
-- CHECK: PortDirectBuildTest got: ("none",True,Empty)
-- CHECK: PortDirectBuildTest got: ("small",True,Small 5)
-- CHECK: PortDirectBuildTest got: ("large",True,Large 100000 "large 100000")
-- CHECK: PortDirectBuildTest model intact: True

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


{-| Sends a payload to the host, which answers on `directIn`.
-}
port directOut : Out -> Cmd msg


{-| Receives the host's answers.
-}
port directIn : (In -> msg) -> Sub msg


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
        { init = \_ -> ( { model = bigModel, left = List.length payloads }, Cmd.batch (List.map directOut (List.reverse payloads)) )
        , update =
            \(Got got) m ->
                let
                    _ =
                        Debug.log "PortDirectBuildTest got" (check got)

                    left =
                        m.left - 1

                    _ =
                        if left == 0 then
                            Debug.log "PortDirectBuildTest model intact" (m.model == bigModel && Dict.size m.model == 20000)

                        else
                            False
                in
                ( { m | left = left }, Cmd.none )
        , subscriptions = \_ -> directIn Got
        }
