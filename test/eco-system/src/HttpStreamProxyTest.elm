module HttpStreamProxyTest exposing (main)

{-| Checks that an `Http.Stream` request to an https URL through an HTTP proxy reports the origin
server's response. The proxy answers CONNECT with a response head of its own,
`200 Connection established`, and libcurl passes that head to the header callback unless told not
to. Taken for the final response, it would give `GoodStatus 200 Connection established` with no
headers.

The test server has a proxy port (`ECO_TEST_PROXY_URL`) that tunnels to its HTTPS port. The program
asks for `/status/404` on the HTTPS port through it, and prints the kind, status code and status
text of the response, its content type, and whether the proxy's count of tunnels went up. The count
comes from `/proxy-connects` on the plain port, which `https_proxy` does not affect.

The JavaScript runner's server has the same HTTPS port and proxy, and the JavaScript kernel takes
the proxy from the environment as libcurl does.

-}

-- ENV: https_proxy=${ECO_TEST_PROXY_URL}
-- ENV: HTTPS_PROXY=${ECO_TEST_PROXY_URL}
-- UNSETENV: no_proxy NO_PROXY http_proxy HTTP_PROXY all_proxy ALL_PROXY
-- CHECK: via proxy: BadStatus 404 Status
-- CHECK: content-type: text/plain
-- CHECK: tunnelled: True
-- EXIT: 0

import Bytes exposing (Bytes)
import Dict
import Http
import Http.Method
import Http.Stream
import HttpStreamTestHelp as H
import Stream
import Task exposing (Task)
import TestServerConfig


{-| Asks for `url` with a time limit of 10 seconds. The result is the kind of the response with its
metadata and body, or `Err` with the name of the failure.
-}
get : String -> Task x (Result String ( String, Http.Metadata, Stream.Readable Bytes ))
get url =
    Http.Stream.task
        { method = Http.Method.GET
        , headers = []
        , url = url
        , body = Http.Stream.emptyBody
        , resolver =
            Http.Stream.streamResolver
                (\r ->
                    case r of
                        Http.GoodStatus_ m b ->
                            Ok ( "GoodStatus", m, b )

                        Http.BadStatus_ m b ->
                            Ok ( "BadStatus", m, b )

                        Http.NetworkError_ ->
                            Err "NetworkError"

                        Http.Timeout_ ->
                            Err "Timeout"

                        Http.BadUrl_ u ->
                            Err ("BadUrl " ++ u)
                )
        , timeout = Just 10000
        }
        |> Task.map Ok
        |> Task.onError (\e -> Task.succeed (Err e))


{-| Returns the number of tunnels the proxy has opened, or `Nothing` when the server does not give
one.
-}
proxyConnects : TestServerConfig.Server -> Task x (Maybe Int)
proxyConnects server =
    get (H.url server "/proxy-connects")
        |> Task.andThen
            (\res ->
                case res of
                    Ok ( "GoodStatus", _, b ) ->
                        H.readAllString b
                            |> Task.map String.toInt
                            |> Task.onError (\_ -> Task.succeed Nothing)

                    _ ->
                        Task.succeed Nothing
            )


main =
    H.program
        (\server _ ->
            proxyConnects server
                |> Task.andThen
                    (\before ->
                        get (server.httpsBaseUrl ++ "/status/404")
                            |> Task.andThen
                                (\res ->
                                    proxyConnects server
                                        |> Task.map
                                            (\after ->
                                                let
                                                    tunnelled =
                                                        case ( before, after ) of
                                                            ( Just b, Just a ) ->
                                                                if a > b then
                                                                    "True"

                                                                else
                                                                    "False"

                                                            _ ->
                                                                "n/a"
                                                in
                                                case res of
                                                    Ok ( kind, meta, _ ) ->
                                                        [ "via proxy: " ++ kind ++ " " ++ String.fromInt meta.statusCode ++ " " ++ meta.statusText
                                                        , "content-type: " ++ Maybe.withDefault "-" (Dict.get "content-type" meta.headers)
                                                        , "tunnelled: " ++ tunnelled
                                                        ]

                                                    Err e ->
                                                        [ "via proxy: " ++ e, "tunnelled: " ++ tunnelled ]
                                            )
                                )
                    )
        )
