module UdpEcho exposing (main)

{-| A UDP echo server: it sends each datagram it receives back to the sender.

    eco make src/UdpEcho.elm --output=udp-echo && ./udp-echo 7001
    or: eco run src/UdpEcho.elm -- 7001
    echo hello | nc -u -w1 127.0.0.1 7001

The last line is a client, to run in another terminal. The port is the first argument (default
7001). The server is bound to `127.0.0.1`, so it is reached from the same machine. Once bound, it
runs until the process is stopped.

It shows a long-running program: the socket is kept in the model, and datagrams arrive as messages
through a `Socket.Udp.onMessage` subscription.

-}

import Bytes exposing (Bytes)
import Socket
import Socket.Address as Address
import Socket.Udp
import Stream
import System
import Task


{-| The server's socket, and the output streams it reports to.

`socket` is `Nothing` until the socket has been bound.

-}
type alias Model =
    { stdout : Stream.Writable Bytes
    , stderr : Stream.Writable Bytes
    , socket : Maybe Socket.Udp.Socket
    }


{-| The answers to what the program asked for, and the datagrams that arrive.

`Bound` is the answer to the request for a socket made at the start.

`Received` carries a datagram and the endpoint of its sender.

`Sent` needs no action. It follows the start-up message as well as each attempt to send, whether or
not the attempt succeeded.

`Exit` follows the report of a failed bind, and carries the exit status.

-}
type Msg
    = Bound (Result Socket.Error Socket.Udp.Socket)
    | Received Socket.Udp.Datagram
    | Sent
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


{-| Reads the port from the first argument and asks for a socket bound to it.

A missing argument, or one that is not a whole number, gives port 7001.

-}
init : System.Environment -> ( Model, Cmd Msg )
init env =
    let
        port_ =
            env.args
                |> List.drop 1
                |> List.head
                |> Maybe.andThen String.toInt
                |> Maybe.withDefault 7001
    in
    ( { stdout = env.stdout, stderr = env.stderr, socket = Nothing }
    , Task.attempt Bound
        (Socket.Udp.bind (Socket.Udp.defaultBindOptions (Address.loopback Address.IPv4) port_))
    )


{-| Keeps the socket once it is bound, and sends a received datagram back to where it came from.

When the bind fails, the reason goes to stderr and the program then ends with status 1. A failure to
send is ignored.

-}
update : Msg -> Model -> ( Model, Cmd Msg )
update msg model =
    case ( msg, model.socket ) of
        ( Bound (Ok socket), _ ) ->
            let
                local =
                    Socket.Udp.localEndpoint socket
            in
            ( { model | socket = Just socket }
            , Stream.logLine ("listening on " ++ Address.toString local.address ++ ":" ++ String.fromInt local.port_) model.stdout
                |> Task.perform (\_ -> Sent)
            )

        ( Bound (Err err), _ ) ->
            ( model
            , Stream.logLine ("udp-echo: " ++ Socket.errorToString err) model.stderr
                |> Task.perform (\_ -> Exit 1)
            )

        ( Exit code, _ ) ->
            ( model, System.exitWithCode code )

        ( Received datagram, Just socket ) ->
            ( model
            , Socket.Udp.send datagram.from datagram.data socket
                |> Task.attempt (\_ -> Sent)
            )

        _ ->
            ( model, Cmd.none )


{-| Subscribes to the socket's datagrams once there is a socket.

This is what keeps the program running between datagrams: an open socket alone does not.

-}
subscriptions : Model -> Sub Msg
subscriptions model =
    case model.socket of
        Just socket ->
            Socket.Udp.onMessage socket Received

        Nothing ->
            Sub.none
