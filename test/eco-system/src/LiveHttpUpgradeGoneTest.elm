module LiveHttpUpgradeGoneTest exposing (main)

{-| Checks that an upgrade request the program has taken over keeps the program running until its
connection goes away. If that hold ended early, the program could end while a client still waits for
its answer.

A detached Node client connects 300 ms after it starts, sends a WebSocket opening request, and ends
its connection 500 ms after sending it. The program drops its `onRequest` subscription, takes the
request over with `upgradeRequest`, and then neither accepts nor rejects the `Upgrade`, so that only
the pending handshake keeps it running. The event loop is first empty when the client has gone, and
only then does the program accept the `Upgrade`, which must fail with a `SocketError` of kind
`ConnectionReset`. Had the hold ended early, the connection would still be open and the accept would
succeed.

There is no bound on the time, because how soon the upgrade resolves depends on the load of the
host.

-}

-- CHECK: upgraded
-- CHECK: accept: SocketError ConnectionReset
-- EXIT: 0

import ErrorNames
import Http.Server as Server
import LiveTestHelp as L
import Socket
import Socket.Address as Address exposing (Family(..))
import System
import Task
import Time
import WebSocket


{-| What happens to the program: answers to its requests, and the empty event loop.

`Upgraded` carries the upgrade with the time it was taken over.

`Empty` says that the event loop is empty, and `EmptyAt` follows it with the time.

`Logged` and `Peer` need no action. `Peer` is what the client process reports.

-}
type Msg
    = Started (Result Server.Error Server.Server)
    | GotRequest Server.Request Server.Response
    | Upgraded (Result WebSocket.Error ( WebSocket.Upgrade, Time.Posix ))
    | Empty
    | EmptyAt Time.Posix
    | Accepted (Result WebSocket.Error (WebSocket.WebSocket WebSocket.Whole))
    | Logged
    | Peer


{-| The state of the program. `done` says that a request has arrived, which ends the `onRequest`
subscription. The time in `upgrade` is not used.
-}
type alias Model =
    { env : System.Environment
    , server : Maybe Server.Server
    , done : Bool
    , upgrade : Maybe ( WebSocket.Upgrade, Time.Posix )
    }


{-| Returns the Node program of the client, which connects to `port_` on the loopback address. It
exits after 20 seconds at the latest.
-}
client : Int -> String
client port_ =
    String.join ""
        [ "setTimeout(()=>{const s=require('net').connect(" ++ String.fromInt port_ ++ ",'127.0.0.1',()=>{"
        , "s.write('GET / HTTP/1.1\\r\\nHost: 127.0.0.1\\r\\nUpgrade: websocket\\r\\nConnection: Upgrade\\r\\n"
        , "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\\r\\nSec-WebSocket-Version: 13\\r\\n\\r\\n');"
        , "setTimeout(()=>s.end(),500);});"
        , "s.on('error',()=>process.exit(0));s.on('close',()=>process.exit(0));},300);"
        , "setTimeout(()=>process.exit(0),20000);"
        ]


main : Platform.Program System.Environment Model Msg
main =
    Platform.worker
        { init =
            \env ->
                ( { env = env, server = Nothing, done = False, upgrade = Nothing }
                , Task.attempt Started (Server.listen (Server.defaultListenOptions (Address.loopback IPv4) 0))
                )
        , update =
            \msg model ->
                case msg of
                    Started (Ok server) ->
                        ( { model | server = Just server }, L.node Peer (client (Server.endpoint server).port_) )

                    Started (Err e) ->
                        ( model, L.log model.env Logged ("error " ++ Server.errorToString e) )

                    GotRequest request response ->
                        ( { model | done = True }
                        , Server.upgradeRequest request response
                            |> Task.andThen (\u -> Task.map (\t -> ( u, t )) Time.now)
                            |> Task.attempt Upgraded
                        )

                    Upgraded (Ok u) ->
                        ( { model | upgrade = Just u }, L.log model.env Logged "upgraded" )

                    Upgraded (Err e) ->
                        ( model, L.log model.env Logged ("upgrade error " ++ WebSocket.errorToString e) )

                    Empty ->
                        ( model, Task.perform EmptyAt Time.now )

                    EmptyAt _ ->
                        case model.upgrade of
                            Just ( upgrade, _ ) ->
                                ( model, Task.attempt Accepted (WebSocket.accept WebSocket.defaultAcceptOptions upgrade) )

                            Nothing ->
                                ( model, L.log model.env Logged "empty before the upgrade" )

                    Accepted (Ok ws) ->
                        ( model
                        , Cmd.batch
                            [ L.log model.env Logged "accept: ok"
                            , WebSocket.close WebSocket.Normal "" ws |> Task.attempt (\_ -> Logged)
                            ]
                        )

                    Accepted (Err e) ->
                        ( model, L.log model.env Logged ("accept: " ++ ErrorNames.webSocketError e) )

                    Logged ->
                        ( model, Cmd.none )

                    Peer ->
                        ( model, Cmd.none )
        , subscriptions =
            \model ->
                Sub.batch
                    [ System.onEmptyEventLoop Empty
                    , case ( model.server, model.done ) of
                        ( Just server, False ) ->
                            Server.onRequest server GotRequest

                        _ ->
                            Sub.none
                    ]
        }
