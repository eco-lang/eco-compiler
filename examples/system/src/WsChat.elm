module WsChat exposing (main)

{-| A WebSocket chat server: a text message from one client is sent to every client in the chat, the
sender included.

    eco make src/WsChat.elm --output=ws-chat && ./ws-chat 9002
    or: eco run src/WsChat.elm -- 9002

Open `http://127.0.0.1:9002/` in a few browser windows (the page is a small chat client), or use
`src/WsClient.elm`:

    ./ws-client ws://127.0.0.1:9002/chat

The port is the first argument (default 9002). The server listens on `127.0.0.1`, so it is reached
from the same machine. Once listening, it runs until the process is stopped.

Each client gets a name (`guest1`, `guest2`, ...); joins and leaves are announced. The connections
are kept in the model, and messages arrive through `WebSocket.onMessage` subscriptions, one per
connection.

-}

import Bytes exposing (Bytes)
import Dict exposing (Dict)
import Http.Server as Server exposing (Request, Response, Server)
import Socket
import Socket.Address as Address
import Stream
import System
import Task
import WebSocket


{-| A client in the chat: the name it is shown under, and its connection.
-}
type alias Client =
    { name : String
    , ws : WebSocket.WebSocket WebSocket.Whole
    }


{-| The server, the clients in the chat, and the output streams the program reports to.

`server` is `Nothing` until the server is listening. `clients` is keyed by the number in each
client's name. `nextId` is the number for the next connection; one whose handshake fails uses its
number up, so the names can skip numbers.

-}
type alias Model =
    { stdout : Stream.Writable Bytes
    , stderr : Stream.Writable Bytes
    , server : Maybe Server
    , clients : Dict Int Client
    , nextId : Int
    }


{-| The answers to what the program asked for, and what clients do.

`Started` is the answer to the request to listen made at the start.

`Received` carries an HTTP request, which may ask to become a WebSocket, and its response.

`Joined` is the outcome of a WebSocket handshake, with the number given to the client.

`Said` carries a client's name and a message from it.

`Left` carries the number of a client whose connection has ended, and how it ended.

`Done` needs no action. It follows a log line or an attempt to send, whether or not that succeeded.

`Exit` follows the report of a failure to listen, and carries the exit status.

-}
type Msg
    = Started (Result Server.Error Server)
    | Received Request Response
    | Joined Int (Result WebSocket.Error (WebSocket.WebSocket WebSocket.Whole))
    | Said String WebSocket.Message
    | Left Int WebSocket.CloseInfo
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

A missing argument, or one that is not a whole number, gives port 9002.

-}
init : System.Environment -> ( Model, Cmd Msg )
init env =
    let
        port_ =
            env.args |> List.drop 1 |> List.head |> Maybe.andThen String.toInt |> Maybe.withDefault 9002
    in
    ( { stdout = env.stdout, stderr = env.stderr, server = Nothing, clients = Dict.empty, nextId = 1 }
    , Server.listen (Server.defaultListenOptions (Address.loopback Address.IPv4) port_)
        |> Task.attempt Started
    )


{-| Answers HTTP requests, and keeps the chat's clients up to date as they join, speak and leave.

A request to open a WebSocket is treated as one whatever its path. Any other request gets the chat
page at `/` and a 404 elsewhere. A client is added once its handshake has succeeded; it is told its
name, and the chat, itself included, is told that it joined.

When listening fails, the reason goes to stderr and the program then ends with status 1. A failed
handshake is only reported.

-}
update : Msg -> Model -> ( Model, Cmd Msg )
update msg model =
    case msg of
        Started (Ok server) ->
            ( { model | server = Just server }
            , log model.stdout ("ws-chat: open http://127.0.0.1:" ++ String.fromInt (Server.endpoint server).port_ ++ "/")
            )

        Started (Err err) ->
            ( model
            , Stream.logLine ("ws-chat: " ++ Server.errorToString err) model.stderr
                |> Task.perform (\_ -> Exit 1)
            )

        Received request response ->
            if request.upgrade == Just Server.WebSocketUpgrade then
                ( { model | nextId = model.nextId + 1 }
                , Server.upgradeRequest request response
                    |> Task.andThen (WebSocket.accept WebSocket.defaultAcceptOptions)
                    |> Task.attempt (Joined model.nextId)
                )

            else if request.url.path == "/" then
                ( model
                , response
                    |> Server.setHeader "Content-Type" "text/html; charset=utf-8"
                    |> Server.setBody page
                    |> Server.send
                )

            else
                ( model, response |> Server.setStatus 404 |> Server.setBody "not found\n" |> Server.send )

        Joined id (Ok ws) ->
            let
                client =
                    { name = "guest" ++ String.fromInt id, ws = ws }

                clients =
                    Dict.insert id client model.clients
            in
            ( { model | clients = clients }
            , Cmd.batch
                [ send ws ("* you are " ++ client.name)
                , broadcast clients ("* " ++ client.name ++ " joined")
                ]
            )

        Joined _ (Err err) ->
            ( model, log model.stderr ("ws-chat: " ++ WebSocket.errorToString err) )

        Said name message ->
            case message of
                WebSocket.Text text ->
                    ( model, broadcast model.clients (name ++ ": " ++ text) )

                WebSocket.Binary _ ->
                    -- Binary messages are not part of this chat.
                    ( model, Cmd.none )

        Left id _ ->
            case Dict.get id model.clients of
                Just client ->
                    let
                        clients =
                            Dict.remove id model.clients
                    in
                    ( { model | clients = clients }, broadcast clients ("* " ++ client.name ++ " left") )

                Nothing ->
                    ( model, Cmd.none )

        Done ->
            ( model, Cmd.none )

        Exit code ->
            ( model, System.exitWithCode code )


{-| Creates a command that sends `text` to each of `clients`.
-}
broadcast : Dict Int Client -> String -> Cmd Msg
broadcast clients text =
    Dict.values clients |> List.map (\client -> send client.ws text) |> Cmd.batch


{-| Creates a command that sends a text message on one connection, ignoring a failure, such as that
of a connection that is closing.
-}
send : WebSocket.WebSocket WebSocket.Whole -> String -> Cmd Msg
send ws text =
    Stream.write (WebSocket.Text text) (WebSocket.writable ws)
        |> Task.attempt (\_ -> Done)


{-| Creates a command that writes a line to `stream`, ignoring a failure.
-}
log : Stream.Writable Bytes -> String -> Cmd Msg
log stream line =
    Stream.logLine line stream |> Task.perform (\_ -> Done)


{-| Subscribes to the server's requests once there is a server, and to the messages and the end of
each client's connection.

The set follows the model: a client's subscriptions start when it is added to `clients` and stop
when it is removed.

-}
subscriptions : Model -> Sub Msg
subscriptions model =
    Sub.batch
        ((case model.server of
            Just server ->
                Server.onRequest server Received

            Nothing ->
                Sub.none
         )
            :: (Dict.toList model.clients
                    |> List.concatMap
                        (\( id, client ) ->
                            [ WebSocket.onMessage client.ws (Said client.name)
                            , WebSocket.onClose client.ws (Left id)
                            ]
                        )
               )
        )


{-| The chat page: a small client in HTML and JavaScript.

It opens a WebSocket to `/chat` on the host it was loaded from, shows each message on a line and
sends what is typed into its form.

-}
page : String
page =
    """<!doctype html>
<meta charset="utf-8">
<title>ws-chat</title>
<pre id="log"></pre>
<form id="form"><input id="text" autofocus autocomplete="off" size="60"> <button>Send</button></form>
<script>
const log = document.getElementById('log');
const ws = new WebSocket((location.protocol === 'https:' ? 'wss://' : 'ws://') + location.host + '/chat');
ws.onmessage = (e) => { log.textContent += e.data + '\\n'; };
ws.onclose = () => { log.textContent += '* disconnected\\n'; };
document.getElementById('form').onsubmit = (e) => {
  e.preventDefault();
  const input = document.getElementById('text');
  if (input.value) { ws.send(input.value); input.value = ''; }
};
</script>
"""
