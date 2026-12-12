port module PortDirectBuildNamedTest exposing (main)

{-| Appendix C of plans/native-port-values.md: a host transforms the bytes nested
in a record with a direct build (`put_bytes_fill_from` from a pinned value), and a
second host makes the mistake the appendix warns of, reading the payload's bytes
inside the build after a builder call: with a collection forced at the start of
every direct-builder call (`ECO_TEST_DIRECT_COLLECT`), that read is refused as
stale (ECO_VALUE_STALE, eco::StaleValue in C++), and the host answers with the
name "stale" and the bytes from its pin.

The hosts are test/support/DirectHarness.hpp (`sealNamed` -> `sealedNamed`,
`sealNamedStale` -> `sealedNamedStale`).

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


type alias Named =
    { name : String, data : Bytes }


port sealNamed : Named -> Cmd msg


port sealedNamed : (Named -> msg) -> Sub msg


port sealNamedStale : Named -> Cmd msg


port sealedNamedStale : (Named -> msg) -> Sub msg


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


notes : Named
notes =
    { name = "notes", data = Encode.encode (Encode.string "aetp") }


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
