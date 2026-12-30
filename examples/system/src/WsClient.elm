module WsClient exposing (main)

{-| An example of a WebSocket client written with eco/system: it connects to a URL, sends the
messages given on the command line and prints the messages it receives.

    eco make src/WsClient.elm --output=ws-client
    ./ws-client ws://127.0.0.1:9001/ hello world     # against src/WsEchoServer.elm
    or: eco run src/WsClient.elm -- ws://127.0.0.1:9001/ hello world
    ./ws-client wss://127.0.0.1:9443/ --cacert ca.pem hi

    ws-client URL [--cacert FILE | --insecure] [--no-compression] [MESSAGE ...]

Each `MESSAGE` is sent as a text message, and all are sent before any answer is read. The client
then closes the connection once it has printed as many messages as it sent, which suits an echo
server. Without a `MESSAGE` it prints messages until the connection ends. Text messages are printed
as they are, binary ones as `<binary N bytes>`. If nothing has failed, a last line tells how the
connection ended.

For a `wss` URL, `--cacert FILE` trusts only the certificate authorities in the PEM file (for a test
server), and `--insecure` accepts any certificate. By default the system's certificate authorities
are trusted. `--no-compression` does not offer the server permessage-deflate, the WebSocket
compression extension.

The program has no state and reacts to no events, so it is one task run by `System.simpleProgram`,
and `run` is that task from connecting to closing. A failure is reported on standard error with exit
code 1, and a missing URL or an unknown option with exit code 2.

-}

import Bytes exposing (Bytes)
import Bytes.Decode
import FileSystem
import Path
import Socket
import Socket.Tls
import Stream
import System
import Task exposing (Task)
import WebSocket


{-| What the command line asked for.

`url` is `Nothing` until `parseArgs` has met it. `caFile` is the path given with `--cacert`.

-}
type alias Options =
    { url : Maybe String
    , caFile : Maybe String
    , insecure : Bool
    , compression : Bool
    , messages : List String
    }


{-| The program: it reads the arguments and does what they ask. The first of `env.args` is the program's
own name, so it is dropped.
-}
main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            case parseArgs (List.drop 1 env.args) { url = Nothing, caFile = Nothing, insecure = False, compression = True, messages = [] } of
                Ok ({ url } as options) ->
                    case url of
                        Just u ->
                            run env.stdout u options
                                |> Task.onError
                                    (\problem ->
                                        Stream.logLine ("ws-client: " ++ problem) env.stderr
                                            |> Task.andThen (\_ -> System.setExitCode 1)
                                    )

                        Nothing ->
                            usage env.stderr "missing URL"

                Err problem ->
                    usage env.stderr problem
        )


{-| Reports a mistake in the arguments on `stderr`, with the usage line, and sets exit code 2.
-}
usage : Stream.Writable Bytes -> String -> Task Never ()
usage stderr problem =
    Stream.logLine ("ws-client: " ++ problem ++ "\nusage: ws-client URL [--cacert FILE | --insecure] [--no-compression] [MESSAGE ...]") stderr
        |> Task.andThen (\_ -> System.setExitCode 2)


{-| Returns `options` with the arguments in `args` added, or a message about an unknown option.

The first argument that is not an option is the URL, and the others are messages. A message that
starts with `--` cannot be sent, because it is read as an option. `options.messages` is built up in
reverse, and put in order at the end.

-}
parseArgs : List String -> Options -> Result String Options
parseArgs args options =
    case args of
        [] ->
            Ok { options | messages = List.reverse options.messages }

        "--cacert" :: file :: rest ->
            parseArgs rest { options | caFile = Just file }

        "--insecure" :: rest ->
            parseArgs rest { options | insecure = True }

        "--no-compression" :: rest ->
            parseArgs rest { options | compression = False }

        arg :: rest ->
            if String.startsWith "--" arg then
                Err ("unknown option " ++ arg)

            else if options.url == Nothing then
                parseArgs rest { options | url = Just arg }

            else
                parseArgs rest { options | messages = arg :: options.messages }


{-| Connects to `url`, sends the messages, prints what arrives and then how the connection ended. Fails
with a message for people to read.
-}
run : Stream.Writable Bytes -> String -> Options -> Task String ()
run stdout url options =
    verification options
        |> Task.andThen
            (\v ->
                let
                    d =
                        WebSocket.defaultConnectOptions url

                    connectOptions =
                        { d
                            | verification = v
                            , compression =
                                if options.compression then
                                    d.compression

                                else
                                    Nothing
                        }
                in
                WebSocket.connect connectOptions |> Task.mapError WebSocket.errorToString
            )
        |> Task.andThen
            (\ws ->
                Stream.logLine ("connected to " ++ url ++ describe ws) stdout
                    |> Task.andThen (\_ -> sendAll options.messages ws)
                    |> Task.andThen
                        (\_ ->
                            receive stdout
                                (if List.isEmpty options.messages then
                                    -1

                                 else
                                    List.length options.messages
                                )
                                ws
                        )
                    |> Task.andThen (\_ -> WebSocket.awaitClose ws)
                    |> Task.andThen (\info -> Stream.logLine (describeClose info) stdout)
            )


{-| Returns which server certificates to accept. If both `--cacert` and `--insecure` were given,
`--cacert` counts.

A file that cannot be decoded as text is treated as an empty one, which holds no certificates.

-}
verification : Options -> Task String Socket.Tls.Verification
verification options =
    case options.caFile of
        Just file ->
            FileSystem.readFile (Path.fromPosixString file)
                |> Task.mapError FileSystem.errorToString
                |> Task.map
                    (\bytes ->
                        Bytes.Decode.decode (Bytes.Decode.string (Bytes.width bytes)) bytes
                            |> Maybe.withDefault ""
                            |> Socket.Tls.TrustedCertificates
                    )

        Nothing ->
            if options.insecure then
                Task.succeed Socket.Tls.NoVerification

            else
                Task.succeed Socket.Tls.SystemCertificates


{-| Sends the messages in order, each as a text message, waiting for each write to finish.
-}
sendAll : List String -> WebSocket.WebSocket WebSocket.Whole -> Task String ()
sendAll messages ws =
    case messages of
        [] ->
            Task.succeed ()

        text :: rest ->
            Stream.write (WebSocket.Text text) (WebSocket.writable ws)
                |> Task.mapError Stream.errorToString
                |> Task.andThen (\_ -> sendAll rest ws)


{-| Prints `remaining` more messages and then closes the connection. If `remaining` is negative it never
reaches 0, so messages are printed for as long as they arrive.

The task ends early, without failing, when the server has closed the connection.

-}
receive : Stream.Writable Bytes -> Int -> WebSocket.WebSocket WebSocket.Whole -> Task String ()
receive stdout remaining ws =
    if remaining == 0 then
        WebSocket.close WebSocket.Normal "" ws |> Task.mapError WebSocket.errorToString

    else
        Stream.read (WebSocket.readable ws)
            |> Task.map Just
            |> Task.onError
                (\err ->
                    case err of
                        Stream.Closed ->
                            Task.succeed Nothing

                        _ ->
                            Task.fail (Stream.errorToString err)
                )
            |> Task.andThen
                (\received ->
                    case received of
                        Just message ->
                            Stream.logLine (showMessage message) stdout
                                |> Task.andThen (\_ -> receive stdout (remaining - 1) ws)

                        Nothing ->
                            Task.succeed ()
                )


{-| Returns the line to print for a message: the text itself, or the size of binary data.
-}
showMessage : WebSocket.Message -> String
showMessage message =
    case message of
        WebSocket.Text text ->
            text

        WebSocket.Binary bytes ->
            "<binary " ++ String.fromInt (Bytes.width bytes) ++ " bytes>"


{-| Returns what the opening handshake agreed on, to follow the URL in the first line printed: the
subprotocol and the compression, each only if there is one.
-}
describe : WebSocket.WebSocket WebSocket.Whole -> String
describe ws =
    (case WebSocket.protocol ws of
        Just p ->
            " (protocol " ++ p ++ ")"

        Nothing ->
            ""
    )
        ++ (case WebSocket.compression ws of
                Just _ ->
                    " with permessage-deflate"

                Nothing ->
                    ""
           )


{-| Returns the line that tells how the connection ended: the close code, the reason if there is one,
and whether the end was clean, meaning that the server's Close frame arrived.
-}
describeClose : WebSocket.CloseInfo -> String
describeClose info =
    "closed: "
        ++ closeCodeName info.code
        ++ (if String.isEmpty info.reason then
                ""

            else
                " \"" ++ info.reason ++ "\""
           )
        ++ (if info.clean then
                " (clean)"

            else
                " (not clean)"
           )


{-| Returns the number of a close code, followed by its name if it has one.
-}
closeCodeName : WebSocket.CloseCode -> String
closeCodeName code =
    case code of
        WebSocket.Normal ->
            "1000 Normal"

        WebSocket.GoingAway ->
            "1001 GoingAway"

        WebSocket.ProtocolError ->
            "1002 ProtocolError"

        WebSocket.UnsupportedData ->
            "1003 UnsupportedData"

        WebSocket.NoStatus ->
            "1005 NoStatus"

        WebSocket.Abnormal ->
            "1006 Abnormal"

        WebSocket.InvalidData ->
            "1007 InvalidData"

        WebSocket.PolicyViolation ->
            "1008 PolicyViolation"

        WebSocket.MessageTooBig ->
            "1009 MessageTooBig"

        WebSocket.MandatoryExtension ->
            "1010 MandatoryExtension"

        WebSocket.InternalError ->
            "1011 InternalError"

        WebSocket.Other n ->
            String.fromInt n
