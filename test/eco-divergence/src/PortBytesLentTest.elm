port module PortBytesLentTest exposing (main)

{-| A host can lend a large buffer to the program instead of having it copied into the heap. The
program's value then reads the host's memory, so releasing the buffer while the value is still
reachable would leave the program reading freed memory, and never releasing it would leak. This
program checks when the host's release function runs.

The host is `lendOut` in test/support/DirectHarness.hpp. Ops 0, 1 and 2 each lend a 64 KiB buffer
to `lendIn`, by three routes: `eco_port_send_buffer`, a direct builder's `eco_put_bytes_lent`, and
a snapshot builder's `eco_put_bytes_lent` sent as an owned value. Op 3 answers on `lendCount` with
a direct build, and `ECO_TEST_DIRECT_COLLECT=1` makes that build run minor and major collections.
Op 4 answers with the number of buffers released so far. Op 5 lends a String of 20000 UTF-16 units
to `lendText`.

The program keeps all three `Bytes` across a collection, and none may be released. It drops two
and collects, and two must be released; it drops the last, and all three must be. The String must
then read correctly through several `String` functions and be released once dropped. The contents
of each `Bytes` are checked by width, first byte and sum.

On release the host also checks that the buffer still holds what it lent, but a change is only
printed to stderr, and no CHECK line looks for it.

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


{-| Asks the host to do the operation with this number; the module docstring lists them.
-}
port lendOut : Int -> Cmd msg


{-| Receives the buffers lent by ops 0, 1 and 2.
-}
port lendIn : (Bytes -> msg) -> Sub msg


{-| Receives the answers of ops 3 and 4: zero for op 3, the number of releases for op 4.
-}
port lendCount : (Int -> msg) -> Sub msg


{-| Receives the String lent by op 5.
-}
port lendText : (String -> msg) -> Sub msg


{-| An arrival on `lendIn`, `lendCount` or `lendText`.
-}
type Msg
    = Lent Bytes
    | Count Int
    | LentText String


{-| Where the test is, from waiting for the three buffers to the end.

`Collecting` waits for the answer of op 3 and `Reporting` for the answer of op 4. Both carry the
round: 0 with all three buffers kept, 1 with only the second kept, 2 with none, 3 after the
String.

`Texting` waits for the lent String, and `Settling` for one extra collection after it.

-}
type Stage
    = Lending
    | Collecting Int
    | Reporting Int
    | Texting
    | Settling
    | Done


{-| The lent `Bytes` the program still holds, keyed by the op that lent them, and where the test
is.
-}
type alias Model =
    { kept : Dict Int Bytes, stage : Stage }


{-| Returns the first byte, which is the number of the op that lent the buffer, and the sum of all
bytes.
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


{-| Returns the op, the width and the `summary` of each kept value.
-}
describe : Dict Int Bytes -> List ( Int, Int, ( Int, Int ) )
describe kept =
    Dict.toList kept
        |> List.map
            (\( op, b ) -> ( op, Bytes.width b, summary b ))


{-| Moves the test to its next stage, logging a result where the stage has one.
-}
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
            -- The message that carried the String is a root while it is dispatched, so a second
            -- collection runs one round later, once the String is out of reach.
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
