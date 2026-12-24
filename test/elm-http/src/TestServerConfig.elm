module TestServerConfig exposing (Server, server)

{-| Most programs that test elm/http need the address of the test runner's HTTP server
(test/TestHttpServer.hpp, or the JavaScript runner's own server), which differs from run to run.

The runner starts the server on ephemeral ports and passes its URLs to the test programs through the
environment (`ECO_TEST_HTTP_URL` and `ECO_TEST_HTTPS_URL`, set by test/TestServerConfig.hpp for the
native runners). This module reads them when the program runs, so it is ordinary checked-in source:
nothing is generated or recompiled per run.

-}

import Dict
import System
import Task exposing (Task)


{-| The base URLs of the test server, without a slash at the end.
-}
type alias Server =
    { baseUrl : String
    , httpsBaseUrl : String
    }


{-| Reads the environment variable `name`. An unset one gives a URL that nothing is expected to
listen on, so that the test fails visibly instead of reaching some other server.
-}
lookup : String -> Task x String
lookup name =
    System.environmentVariables
        |> Task.map (Dict.get name >> Maybe.withDefault ("http://127.0.0.1:9/" ++ name ++ "-unset"))


{-| A task that reads the URLs of the test server from the environment.
-}
server : Task x Server
server =
    Task.map2 Server (lookup "ECO_TEST_HTTP_URL") (lookup "ECO_TEST_HTTPS_URL")
