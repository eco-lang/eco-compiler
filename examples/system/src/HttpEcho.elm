module HttpEcho exposing (main)

{-| An HTTP echo server: it answers a request with the request's own method, URL and body, as text.

    eco make src/HttpEcho.elm --output=http-echo && ./http-echo 8080
    or: eco run src/HttpEcho.elm -- 8080
    curl -d hello http://127.0.0.1:8080/some/path

The last line is a client, to run in another terminal. The port is the first argument (default
8080). The server listens on `127.0.0.1`, so it is reached from the same machine. Once listening, it
runs until the process is stopped.

It shows a long-running program: requests arrive as messages through an `Http.Server.onRequest`
subscription, each with a `Response` to fill in and send.

-}

import Bytes exposing (Bytes)
import Http.Method
import Http.Server as Server exposing (Request, Response, Server)
import Stream
import System
import Task
import Url


{-| The running server, and the output streams it reports to.

`server` is `Nothing` until the server is listening.

-}
type alias Model =
    { stdout : Stream.Writable Bytes
    , stderr : Stream.Writable Bytes
    , server : Maybe Server
    }


{-| The answers to what the program asked for, and the requests that clients make.

`Started` is the answer to the request to listen made at the start.

`Received` carries a request and the response that will answer it.

`Logged` follows the start-up message and needs no action.

`Exit` follows the report of a failure to listen, and carries the exit status.

-}
type Msg
    = Started (Result Server.Error Server)
    | Received Request Response
    | Logged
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

A missing argument, or one that is not a whole number, gives port 8080.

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
                |> Maybe.withDefault 8080
    in
    ( { stdout = env.stdout, stderr = env.stderr, server = Nothing }
    , Task.attempt Started (Server.listenOnHost "127.0.0.1" port_)
    )


{-| Keeps the server once it is listening, and answers a request with status 200 and its echo.

When listening fails, the reason goes to stderr and the program then ends with status 1.

-}
update : Msg -> Model -> ( Model, Cmd Msg )
update msg model =
    case msg of
        Started (Ok server) ->
            ( { model | server = Just server }
            , Stream.logLine ("listening on http://127.0.0.1:" ++ String.fromInt (Server.endpoint server).port_) model.stdout
                |> Task.perform (\_ -> Logged)
            )

        Started (Err err) ->
            ( model
            , Stream.logLine ("http-echo: " ++ Server.errorToString err) model.stderr
                |> Task.perform (\_ -> Exit 1)
            )

        Received request response ->
            ( model
            , response
                |> Server.setStatus 200
                |> Server.setHeader "Content-Type" "text/plain; charset=utf-8"
                |> Server.setBodyAsString (echo request)
                |> Server.send
            )

        Logged ->
            ( model, Cmd.none )

        Exit code ->
            ( model, System.exitWithCode code )


{-| Returns the text that answers a request: its method and URL on one line, then its body and a
newline.

A body that is not valid UTF-8 is left out.

-}
echo : Request -> String
echo request =
    Http.Method.toString request.method
        ++ " "
        ++ Url.toString request.url
        ++ "\n"
        ++ Maybe.withDefault "" (Server.bodyAsString request)
        ++ "\n"


{-| Subscribes to the server's requests once there is a server.

This is what keeps the program running between requests: a listening server alone does not.

-}
subscriptions : Model -> Sub Msg
subscriptions model =
    case model.server of
        Just server ->
            Server.onRequest server Received

        Nothing ->
            Sub.none
