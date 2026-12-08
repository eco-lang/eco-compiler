port module PortDirectBuildTest exposing (main)

{-| A host answers each outgoing payload, inside the delivery, with a value built
straight into the Elm heap (a direct builder, plans/native-port-values.md step 8):
the name and the list shared from the payload, the bytes written reversed from
the payload's own bytes, and a custom value. A minor collection runs at the start
of every direct-builder call (and a major one every third, `ECO_TEST_DIRECT_COLLECT`),
so every build runs with its values and the program's moving; the program keeps
a large model across the port calls and checks it afterwards.

The host is test/support/DirectHarness.hpp (`directOut` -> `directIn`).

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


type Size
    = Empty
    | Small Int
    | Large Int String


type alias Out =
    { name : String, data : Bytes, items : List Int }


type alias In =
    { name : String, reversed : Bytes, items : List Int, size : Size }


port directOut : Out -> Cmd msg


port directIn : (In -> msg) -> Sub msg


bytesOf : List Int -> Bytes
bytesOf ns =
    Encode.encode (Encode.sequence (List.map Encode.unsignedInt8 ns))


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


payloads : List Out
payloads =
    [ { name = "none", data = bytesOf [], items = [] }
    , { name = "small", data = bytesOf [ 1, 2, 3, 4, 5 ], items = [ 7, 8 ] }
    , { name = "large", data = bytesOf (List.map (\i -> modBy 251 i) (List.range 1 100000)), items = List.range 1 1000 }
    ]


{-| A large live model, kept across every port call and checked at the end.
-}
bigModel : Dict Int String
bigModel =
    Dict.fromList (List.map (\i -> ( i, "value " ++ String.fromInt i )) (List.range 1 20000))


type alias Model =
    { model : Dict Int String, left : Int }


type Msg
    = Got In


{-| The name, whether the bytes came back reversed and the list unchanged, and the size.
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
