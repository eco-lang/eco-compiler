module WsEchoServer exposing (main)

{-| An example of a WebSocket server written with eco/system: it sends a client's messages back
unchanged.

    eco make src/WsEchoServer.elm --output=ws-echo-server && ./ws-echo-server 9001
    or: eco run src/WsEchoServer.elm -- 9001
    ./ws-client ws://127.0.0.1:9001/ hello      # examples/system/src/WsClient.elm

Arguments, all optional, in any order:

  - a port number (default 9001; the server listens on 127.0.0.1);
  - `--tls CERT KEY`: serve `https` and `wss` with the PEM certificate chain and private key in
    these files;
  - `--http2`: also serve HTTP/2 (needs `--tls`, because a client chooses HTTP/2 during the TLS
    handshake);
  - `--no-compression`: decline permessage-deflate, the WebSocket compression extension (by default
    it is accepted, without context takeover);
  - `--context-takeover`: accept permessage-deflate with context takeover, which lets a message be
    compressed by reference to earlier ones.

A WebSocket begins as an HTTP request that asks to be upgraded, so the program is an `Http.Server`.
It has three steps. `start` listens, `subscriptions` asks for the server's requests, and `update`
answers each one: a request for a WebSocket is taken over with `Http.Server.upgradeRequest`,
accepted with `WebSocket.accept` and handed to `echo`, and any other request gets a short text.
Each WebSocket has a task of its own, so one that is waiting for a message does not hold up the
others.

The server runs until the process is stopped. If it cannot start, it ends with exit code 1.

-}

import Bytes exposing (Bytes)
import Bytes.Decode
import FileSystem
import Http.Server as Server exposing (Request, Response, Server)
import Path
import Socket.Address as Address
import Stream
import System
import Task exposing (Task)
import WebSocket


{-| What the command line asked for.

`tls` holds the paths of the certificate file and the key file, in that order, or `Nothing` to
serve without TLS. `compression` is `Nothing` when permessage-deflate is to be declined.

-}
type alias Options =
    { port_ : Int
    , tls : Maybe ( String, String )
    , http2 : Bool
    , compression : Maybe WebSocket.ServerCompression
    }


{-| The state of the program. `server` is `Nothing` until the server is listening, and stays `Nothing`
if it cannot start.
-}
type alias Model =
    { stdout : Stream.Writable Bytes
    , stderr : Stream.Writable Bytes
    , options : Options
    , server : Maybe Server
    }


{-| Everything the program is told: the outcome of an effect it asked for, or a request from a client.

`Started` carries the server once it is listening, or the reason it could not start.

`Received` carries a request and the response that answers it.

`Done` says that an effect whose result does not matter has finished. It changes nothing.

-}
type Msg
    = Started (Result String Server)
    | Received Request Response
    | Done


{-| The program. It has no user interface, so it is a `Platform.worker`.
-}
main : Platform.Program System.Environment Model Msg
main =
    Platform.worker
        { init = init
        , update = update
        , subscriptions = subscriptions
        }


{-| Reads the arguments and starts the server, or reports a usage error. The first of `env.args` is the
program's own name, so it is dropped.
-}
init : System.Environment -> ( Model, Cmd Msg )
init env =
    case parseArgs (List.drop 1 env.args) defaultOptions of
        Ok options ->
            ( { stdout = env.stdout, stderr = env.stderr, options = options, server = Nothing }
            , start options |> Task.attempt Started
            )

        Err problem ->
            ( { stdout = env.stdout, stderr = env.stderr, options = defaultOptions, server = Nothing }
            , fail env.stderr (problem ++ "\nusage: ws-echo-server [PORT] [--tls CERT KEY] [--http2] [--no-compression] [--context-takeover]")
            )


{-| The options when there are no arguments.
-}
defaultOptions : Options
defaultOptions =
    { port_ = 9001
    , tls = Nothing
    , http2 = False
    , compression = WebSocket.defaultAcceptOptions.compression
    }


{-| Returns `options` changed by the arguments in `args`, or a message about the first argument that is
not understood. A later argument overrides an earlier one that sets the same option.
-}
parseArgs : List String -> Options -> Result String Options
parseArgs args options =
    case args of
        [] ->
            Ok options

        "--tls" :: cert :: key :: rest ->
            parseArgs rest { options | tls = Just ( cert, key ) }

        "--http2" :: rest ->
            parseArgs rest { options | http2 = True }

        "--no-compression" :: rest ->
            parseArgs rest { options | compression = Nothing }

        "--context-takeover" :: rest ->
            parseArgs rest
                { options
                    | compression =
                        Just { maxWindowBits = 15, contextTakeover = True, threshold = 64 }
                }

        arg :: rest ->
            case String.toInt arg of
                Just n ->
                    parseArgs rest { options | port_ = n }

                Nothing ->
                    Err ("ws-echo-server: unexpected argument " ++ arg)


{-| Reads the certificate and the key if there are any, and creates a server that listens on 127.0.0.1.
Fails with a message for people to read.
-}
start : Options -> Task String Server
start options =
    let
        serverOptions tls =
            let
                d =
                    Server.defaultListenOptions (Address.loopback Address.IPv4) options.port_
            in
            { d
                | tls = tls
                , protocols =
                    if options.http2 then
                        [ Server.Http2, Server.Http1_1 ]

                    else
                        [ Server.Http1_1 ]
            }
    in
    (case options.tls of
        Just ( certFile, keyFile ) ->
            Task.map2
                (\cert key -> Just { certificateChain = cert, privateKey = key, alpn = [] })
                (readText certFile)
                (readText keyFile)

        Nothing ->
            Task.succeed Nothing
    )
        |> Task.andThen
            (\tls ->
                Server.listen (serverOptions tls)
                    |> Task.mapError Server.errorToString
            )


{-| Reads a file as UTF-8 text. Fails with a message when the file cannot be read or decoded.
-}
readText : String -> Task String String
readText file =
    FileSystem.readFile (Path.fromPosixString file)
        |> Task.mapError FileSystem.errorToString
        |> Task.andThen
            (\bytes ->
                case Bytes.Decode.decode (Bytes.Decode.string (Bytes.width bytes)) bytes of
                    Just text ->
                        Task.succeed text

                    Nothing ->
                        Task.fail (file ++ ": not UTF-8")
            )


{-| Writes `problem` to standard error and ends the program with exit code 1.

`System.exitWithCode` does not wait for writes in progress, so the message can be lost.

-}
fail : Stream.Writable Bytes -> String -> Cmd Msg
fail stderr problem =
    Cmd.batch
        [ Task.perform (\_ -> Done) (Stream.logLine problem stderr)
        , System.exitWithCode 1
        ]


{-| Reports the address once the server has started, and answers each request.

A failure in the task that serves a WebSocket, such as a refused handshake, ends that task and is
not reported.

-}
update : Msg -> Model -> ( Model, Cmd Msg )
update msg model =
    case msg of
        Started (Ok server) ->
            let
                scheme =
                    if model.options.tls == Nothing then
                        "ws"

                    else
                        "wss"
            in
            ( { model | server = Just server }
            , Stream.logLine
                ("ws-echo-server: listening on "
                    ++ scheme
                    ++ "://127.0.0.1:"
                    ++ String.fromInt (Server.endpoint server).port_
                    ++ "/"
                )
                model.stdout
                |> Task.perform (\_ -> Done)
            )

        Started (Err problem) ->
            ( model, fail model.stderr ("ws-echo-server: " ++ problem) )

        Received request response ->
            if request.upgrade == Just Server.WebSocketUpgrade then
                ( model
                , Server.upgradeRequest request response
                    |> Task.andThen (WebSocket.accept (acceptOptions model.options))
                    |> Task.andThen echo
                    |> Task.onError (\_ -> Task.succeed ())
                    |> Task.perform (\_ -> Done)
                )

            else
                ( model
                , response
                    |> Server.setHeader "Content-Type" "text/plain; charset=utf-8"
                    |> Server.setBody "A WebSocket echo server: connect with a WebSocket client.\n"
                    |> Server.send
                )

        Done ->
            ( model, Cmd.none )


{-| Returns the options for accepting a WebSocket: messages of up to 64 MiB, and no heartbeat, so a
client that has gone silent is not disconnected.
-}
acceptOptions : Options -> WebSocket.AcceptOptions
acceptOptions options =
    let
        d =
            WebSocket.defaultAcceptOptions
    in
    { d
        | maxMessageSize = 64 * 1024 * 1024
        , heartbeat = Nothing
        , compression = options.compression
    }


{-| Sends every message that arrives on `ws` back, one at a time, until a read or a write fails. A read
fails, for example, once the client has closed the connection or the connection has been lost.
-}
echo : WebSocket.WebSocket WebSocket.Whole -> Task x ()
echo ws =
    Stream.read (WebSocket.readable ws)
        |> Task.andThen (\message -> Stream.write message (WebSocket.writable ws))
        |> Task.map (\_ -> True)
        |> Task.onError (\_ -> Task.succeed False)
        |> Task.andThen
            (\more ->
                if more then
                    echo ws

                else
                    Task.succeed ()
            )


{-| Subscribes to the requests of the server, once there is one.
-}
subscriptions : Model -> Sub Msg
subscriptions model =
    case model.server of
        Just server ->
            Server.onRequest server Received

        Nothing ->
            Sub.none
