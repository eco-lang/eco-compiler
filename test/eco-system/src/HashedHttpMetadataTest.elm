module HashedHttpMetadataTest exposing (main)

{-| Checks that `Hash.hashed` follows `==` for a record that kernel code built. elm/http's
JavaScript kernel makes `Http.Metadata` an object whose fields are in another order than the
compiler gives a record literal. `==` ignores the order, so a hash that depended on it would make
two equal records differ once they are `Hashed`.

The program makes one request to the test server and compares the metadata of the response with a
copy written as a record literal, first plain and then `Hashed`.

-}

-- CHECK: metadata: [True,True]

import Hash exposing (hashed)
import Http
import Platform
import Task
import TestServerConfig


{-| The address of the test server, or the result of the request to it. `Got` carries the two
comparisons that `toResult` makes.
-}
type Msg
    = Got (Result String (List Bool))
    | GotServer TestServerConfig.Server


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), Task.perform GotServer TestServerConfig.server )
        , update = update
        , subscriptions = \_ -> Sub.none
        }


{-| Sends a GET request for `/echo-headers` to the test server.
-}
get : TestServerConfig.Server -> Cmd Msg
get server =
    Http.request
        { method = "GET"
        , headers = []
        , url = server.baseUrl ++ "/echo-headers"
        , body = Http.emptyBody
        , expect = Http.expectStringResponse Got toResult
        , timeout = Nothing
        , tracker = Nothing
        }


{-| Compares the metadata of a good response with a copy written as a record literal, by `==` on
the records and by `==` on their `Hashed`.
-}
toResult : Http.Response String -> Result String (List Bool)
toResult response =
    case response of
        Http.GoodStatus_ metadata _ ->
            let
                copy =
                    { url = metadata.url
                    , statusCode = metadata.statusCode
                    , statusText = metadata.statusText
                    , headers = metadata.headers
                    }
            in
            Ok [ metadata == copy, hashed metadata == hashed copy ]

        _ ->
            Err "bad"


{-| Sends the request once the server is known, then logs the comparisons.
-}
update : Msg -> () -> ( (), Cmd Msg )
update msg model =
    case msg of
        GotServer server ->
            ( model, get server )

        Got result ->
            let
                _ =
                    case result of
                        Ok v ->
                            Debug.log "metadata" v

                        Err e ->
                            Debug.log "metadata" [ False ] |> always (Debug.log "error" e |> always [])
            in
            ( model, Cmd.none )
