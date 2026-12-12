port module PortBytesLentTest exposing (main)

{-| Bytes a host lends (plans/native-port-values.md step 9, HEAP_097): a large
lent buffer is never copied into the heap; the program's Bytes value reads the
host's memory, and the host's release comes once the program no longer holds it.

The host is test/support/DirectHarness.hpp (`lendOut`): ops 0, 1 and 2 lend a
64 KiB buffer to `lendIn` through `eco_port_send_buffer`, a direct builder's
`eco_put_bytes_lent` and a snapshot builder's, sent as an owned value. Op 3 is a
collection: its answer on `lendCount` is a direct build, and every direct-builder
call collects (a minor and a major, `ECO_TEST_DIRECT_COLLECT=1`). Op 4 answers
with the number of buffers released so far; each release checks its buffer is
intact.

The program keeps all three values in its model across a collection (none is
released), drops two and collects (two are), then drops the last (all three are).
Last, op 5 lends a String of 20000 units to `lendText` (a direct builder's
`eco_put_string_utf16_lent`), which compiled code and the String kernels read in
place; dropped and collected, it is released too.

-}

-- DIVERGENCE: Elm 0.19.1 rejects Bytes port payloads; there is no host-side lending on the JS backend
-- SKIP-JVM: tests host-lent buffers and their release after collection (HEAP_097); the JVM heap has no lending or deterministic release
-- ENV: ECO_TEST_DIRECT_COLLECT=1
-- CHECK: PortBytesLentTest got: [(0,65536,(0,8355840)),(1,65536,(1,8355840)),(2,65536,(2,8355840))]
-- CHECK: PortBytesLentTest kept, released: 0
-- CHECK: PortBytesLentTest kept the second: True
-- CHECK: PortBytesLentTest dropped two, released: 2
-- CHECK: PortBytesLentTest dropped all, released: 3
-- CHECK: PortBytesLentTest text: (20000,("abc","hij"),(2030000,("fghij",True)))
-- CHECK: PortBytesLentTest text dropped, released: 4

import Bytes exposing (Bytes)
import Bytes.Decode as Decode
import Dict exposing (Dict)
import Platform


port lendOut : Int -> Cmd msg


port lendIn : (Bytes -> msg) -> Sub msg


port lendCount : (Int -> msg) -> Sub msg


port lendText : (String -> msg) -> Sub msg


type Msg
    = Lent Bytes
    | Count Int
    | LentText String


{-| Which collect-then-report round is running: 0 with all three kept, 1 with
the second kept, 2 with none, 3 after the String.
-}
type Stage
    = Lending
    | Collecting Int
    | Reporting Int
    | Texting
    | Settling
    | Done


type alias Model =
    { kept : Dict Int Bytes, stage : Stage }


{-| The first byte (the op that lent it) and the sum of all bytes.
-}
summary : Bytes -> ( Int, Int )
summary bytes =
    let
        step ( n, first, acc ) =
            if n <= 0 then
                Decode.succeed (Decode.Done ( first, acc ))

            else
                Decode.map
                    (\b ->
                        Decode.Loop
                            ( n - 1
                            , if first < 0 then
                                b

                              else
                                first
                            , acc + b
                            )
                    )
                    Decode.unsignedInt8
    in
    Decode.decode (Decode.loop ( Bytes.width bytes, -1, 0 ) step) bytes
        |> Maybe.withDefault ( -1, -1 )


describe : Dict Int Bytes -> List ( Int, Int, ( Int, Int ) )
describe kept =
    Dict.toList kept
        |> List.map
            (\( op, b ) -> ( op, Bytes.width b, summary b ))


update : Msg -> Model -> ( Model, Cmd Msg )
update msg model =
    case ( msg, model.stage ) of
        ( Lent b, Lending ) ->
            let
                kept =
                    Dict.insert (Tuple.first (summary b)) b model.kept
            in
            if Dict.size kept == 3 then
                let
                    _ =
                        Debug.log "PortBytesLentTest got" (describe kept)
                in
                ( { kept = kept, stage = Collecting 0 }, lendOut 3 )

            else
                ( { model | kept = kept }, Cmd.none )

        ( Count _, Collecting round ) ->
            ( { model | stage = Reporting round }, lendOut 4 )

        ( Count released, Reporting 0 ) ->
            let
                _ =
                    Debug.log "PortBytesLentTest kept, released" released

                kept =
                    Dict.filter (\op _ -> op == 1) model.kept

                _ =
                    Debug.log "PortBytesLentTest kept the second" (describe kept == [ ( 1, 65536, ( 1, 8355840 ) ) ])
            in
            ( { kept = kept, stage = Collecting 1 }, lendOut 3 )

        ( Count released, Reporting 1 ) ->
            let
                _ =
                    Debug.log "PortBytesLentTest dropped two, released" released
            in
            ( { kept = Dict.empty, stage = Collecting 2 }, lendOut 3 )

        ( Count released, Reporting 2 ) ->
            let
                _ =
                    Debug.log "PortBytesLentTest dropped all, released" released
            in
            ( { model | stage = Texting }, lendOut 5 )

        ( LentText text, Texting ) ->
            let
                _ =
                    Debug.log "PortBytesLentTest text"
                        ( String.length text
                        , ( String.left 3 text, String.right 3 text )
                        , ( String.foldl (\c acc -> acc + Char.toCode c) 0 text
                          , ( String.slice 9995 10000 text, String.contains "jabc" text )
                          )
                        )
            in
            -- The message that carried the String is a root while it is dispatched, so the collection runs one
            -- round later, once the String is out of reach.
            ( { model | stage = Settling }, lendOut 3 )

        ( Count _, Settling ) ->
            ( { model | stage = Collecting 3 }, lendOut 3 )

        ( Count released, Reporting _ ) ->
            let
                _ =
                    Debug.log "PortBytesLentTest text dropped, released" released
            in
            ( { model | stage = Done }, Cmd.none )

        _ ->
            ( model, Cmd.none )


main : Program () Model Msg
main =
    Platform.worker
        { init = \_ -> ( { kept = Dict.empty, stage = Lending }, Cmd.batch [ lendOut 0, lendOut 1, lendOut 2 ] )
        , update = update
        , subscriptions = \_ -> Sub.batch [ lendIn Lent, lendCount Count, lendText LentText ]
        }
