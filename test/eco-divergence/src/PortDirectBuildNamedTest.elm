port module PortDirectBuildNamedTest exposing (main)

{-| When a host builds its answer straight in the Elm heap (a direct build), a collection may run
during a builder call and move the values the host read earlier. A host that goes on using an old
cursor could then read memory the value has left, so the runtime must refuse the cursor as stale,
while a value the host has pinned stays readable.

Two hosts in test/support/DirectHarness.hpp answer a record with the same record, its bytes XORed
with 0x5A. `sealNamed` reads the bytes through a pin. `sealNamedStale` makes the mistake: inside
the build it checks the cursor it took before, and if that is refused with `ECO_VALUE_STALE` it
answers with the name "stale" and the bytes from its pin. `ECO_TEST_DIRECT_COLLECT` forces
collections during the builder calls, so the refusal must happen.

The CHECK lines fix the name and the bytes of both answers.

-}

-- DIVERGENCE: Elm 0.19.1 rejects Bytes port payloads; there is no host-side builder on the JS backend
-- SKIP-JVM: the stale-read refusal needs a moving collector forced inside a direct build (ECO_VALUE_STALE); JVM values do not move
-- ENV: ECO_TEST_DIRECT_COLLECT=2
-- CHECK: PortDirectBuildNamedTest sealed: ("notes",[59,63,46,42])
-- CHECK: PortDirectBuildNamedTest stale: ("stale",[59,63,46,42])

import Bytes exposing (Bytes)
import Bytes.Decode as Decode
import Bytes.Encode as Encode
import Platform


{-| The type all four ports carry.
-}
type alias Named =
    { name : String, data : Bytes }


{-| Sends a record to the host that reads its bytes correctly, through a pin.
-}
port sealNamed : Named -> Cmd msg


{-| Receives the answers to `sealNamed`.
-}
port sealedNamed : (Named -> msg) -> Sub msg


{-| Sends a record to the host that uses an old cursor inside its build.
-}
port sealNamedStale : Named -> Cmd msg


{-| Receives the answers to `sealNamedStale`.
-}
port sealedNamedStale : (Named -> msg) -> Sub msg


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


{-| The record sent to both hosts.
-}
notes : Named
notes =
    { name = "notes", data = Encode.encode (Encode.string "aetp") }


{-| An answer, by the host it came from.
-}
type Msg
    = Sealed Named
    | SealedStale Named


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), Cmd.batch [ sealNamed notes, sealNamedStale notes ] )
        , update =
            \msg model ->
                case msg of
                    Sealed n ->
                        let
                            _ =
                                Debug.log "PortDirectBuildNamedTest sealed" ( n.name, toList n.data )
                        in
                        ( model, Cmd.none )

                    SealedStale n ->
                        let
                            _ =
                                Debug.log "PortDirectBuildNamedTest stale" ( n.name, toList n.data )
                        in
                        ( model, Cmd.none )
        , subscriptions = \_ -> Sub.batch [ sealedNamed Sealed, sealedNamedStale SealedStale ]
        }
