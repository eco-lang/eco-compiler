module TlsGet exposing (main)

{-| Fetches `/` from an HTTPS server over a raw TLS connection and prints the status line.

    eco make src/TlsGet.elm --output=tls-get && ./tls-get example.com
    or: eco run src/TlsGet.elm -- example.com

The host is the first argument, the port the optional second (default 443). Without a host the
program prints a usage line and its exit status is 2; when the fetch fails the status is 1.

It shows the steps of a TLS client: look the host up, connect, write to the connection and read
from it as streams. The server's certificate is checked against the host name and the system's
certificate authorities, as `Socket.Tls.SystemCertificates` describes.

-}

import Socket
import Socket.Tcp
import Socket.Tls
import Stream
import Stream.Transformation
import System
import Task exposing (Task)


{-| The program: one task that fetches from the given host and prints the status line or the error.
-}
main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            case List.drop 1 env.args of
                host :: rest ->
                    let
                        port_ =
                            rest |> List.head |> Maybe.andThen String.toInt |> Maybe.withDefault 443
                    in
                    fetch host port_
                        |> Task.andThen (\statusLine -> Stream.logLine statusLine env.stdout)
                        |> Task.onError
                            (\err ->
                                Stream.logLine ("tls-get: " ++ err) env.stderr
                                    |> Task.andThen (\_ -> System.setExitCode 1)
                            )

                [] ->
                    Stream.logLine "usage: tls-get <host> [port]" env.stderr
                        |> Task.andThen (\_ -> System.setExitCode 2)
        )


{-| Connects to `host` and gives the status line of its answer, or a description of what went wrong.

Only the first address found for the host is tried.

-}
fetch : String -> Int -> Task String String
fetch host port_ =
    Socket.lookup host
        |> Task.mapError Socket.errorToString
        |> Task.andThen
            (\addresses ->
                case addresses of
                    address :: _ ->
                        Socket.Tls.connect (Socket.Tls.defaultClientOptions host)
                            (Socket.Tcp.defaultConnectOptions address port_)
                            |> Task.mapError Socket.Tls.errorToString

                    [] ->
                        Task.fail ("no address for " ++ host)
            )
        |> Task.andThen (request host)


{-| Sends `GET /` on the connection and gives the first line of the answer.

The answer is read until the server ends the connection, which is why the request asks for that
with `Connection: close`.

-}
request : String -> Socket.Connection -> Task String String
request host conn =
    Socket.writable conn
        |> Stream.writeString ("GET / HTTP/1.1\r\nHost: " ++ host ++ "\r\nConnection: close\r\n\r\n")
        |> Task.andThen (\_ -> Stream.awaitAndPipeThrough Stream.Transformation.textDecoder (Socket.readable conn))
        |> Task.andThen (Stream.readUntilClosed (\chunk acc -> Ok (acc ++ chunk)) "")
        |> Task.mapError Stream.errorToString
        |> Task.map (\response -> response |> String.lines |> List.head |> Maybe.withDefault "")
