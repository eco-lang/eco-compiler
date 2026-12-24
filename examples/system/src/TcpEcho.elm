module TcpEcho exposing (main)

{-| A TCP echo server: it sends what arrives on a connection back to the client.

    eco make src/TcpEcho.elm --output=tcp-echo && ./tcp-echo 7000
    or: eco run src/TcpEcho.elm -- 7000
    echo hello | nc -N 127.0.0.1 7000

The last line is a client, to run in another terminal. The port is the first argument (default
7000). The server listens on `127.0.0.1`, so it is reached from the same machine. Once listening, it
runs until the process is stopped.

It shows a long-running program: connections arrive as messages through a `Socket.onConnection`
subscription, and the echo itself is one `Stream.pipeTo` from a connection's readable stream to its
writable one.

-}

import Bytes exposing (Bytes)
import Socket
import Socket.Address as Address
import Socket.Tcp
import Stream
import System
import Task


{-| The server's listener, and the output streams it reports to.

`listener` is `Nothing` until the server is listening.

-}
type alias Model =
    { stdout : Stream.Writable Bytes
    , stderr : Stream.Writable Bytes
    , listener : Maybe Socket.Listener
    }


{-| The answers to what the program asked for, and the connections that clients make.

`Listening` is the answer to the request to listen made at the start.

`Connected` carries a new connection.

`Done` needs no action. It follows the start-up message, and the end of each echo whether or not it
succeeded.

`Exit` follows the report of a failure to listen, and carries the exit status.

-}
type Msg
    = Listening (Result Socket.Error Socket.Listener)
    | Connected Socket.Connection
    | Done
    | Exit Int


{-| The program: a `Platform.worker` whose flags are the `System.Environment`.
-}
main : Platform.Program System.Environment Model Msg
main =
    Platform.worker
        { init = init
        , update = update
        , subscriptions = subscriptions
        }


{-| Reads the port from the first argument and asks to listen on it.

A missing argument, or one that is not a whole number, gives port 7000.

-}
init : System.Environment -> ( Model, Cmd Msg )
init env =
    let
        -- The first entry of args is the program itself, not an argument.
        port_ =
            env.args
                |> List.drop 1
                |> List.head
                |> Maybe.andThen String.toInt
                |> Maybe.withDefault 7000
    in
    ( { stdout = env.stdout, stderr = env.stderr, listener = Nothing }
    , Task.attempt Listening
        (Socket.Tcp.listen (Socket.Tcp.defaultListenOptions (Address.loopback Address.IPv4) port_))
    )


{-| Keeps the listener once there is one, and starts an echo for a new connection.

The echo ends when the client has finished sending: `Stream.pipeTo` then closes the stream back to
the client. An echo that fails is not reported. When listening fails, the reason goes to stderr and
the program then ends with status 1.

-}
update : Msg -> Model -> ( Model, Cmd Msg )
update msg model =
    case msg of
        Listening (Ok listener) ->
            ( { model | listener = Just listener }
            , Stream.logLine ("listening on " ++ endpointToString (Socket.listenerEndpoint listener)) model.stdout
                |> Task.perform (\_ -> Done)
            )

        Listening (Err err) ->
            ( model
            , Stream.logLine ("tcp-echo: " ++ Socket.errorToString err) model.stderr
                |> Task.perform (\_ -> Exit 1)
            )

        Connected conn ->
            ( model
            , Stream.logLine ("connection from " ++ endpointToString (Socket.remoteEndpoint conn)) model.stdout
                |> Task.andThen (\_ -> Stream.pipeTo (Socket.writable conn) (Socket.readable conn))
                |> Task.attempt (\_ -> Done)
            )

        Done ->
            ( model, Cmd.none )

        Exit code ->
            ( model, System.exitWithCode code )


{-| Returns an endpoint as `address:port`, or a fixed description for a Unix domain socket.
-}
endpointToString : Address.Endpoint -> String
endpointToString endpoint =
    case endpoint of
        Address.Inet { address, port_ } ->
            Address.toString address ++ ":" ++ String.fromInt port_

        Address.Unix _ ->
            "a Unix socket"


{-| Subscribes to new connections once there is a listener.

This is what keeps the program running between connections: an open listener alone does not.

-}
subscriptions : Model -> Sub Msg
subscriptions model =
    case model.listener of
        Just listener ->
            Socket.onConnection listener Connected

        Nothing ->
            Sub.none
