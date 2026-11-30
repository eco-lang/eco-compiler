module HashedHttpMetadataTest exposing (main)

{-| `Hash.hashed` follows `==` for a record built by kernel code. elm/http's JavaScript kernel builds
`Http.Metadata` as an object literal with its fields in another order than the compiler gives a
record literal (`_Http_toMetadata`: url, statusCode, statusText, headers); `==` ignores the order, so
the hash must too (src/Eco/Kernel/FNV.js).

-}

-- CHECK: metadata: [True,True]

import Hash exposing (hashed)
import Http
import Platform
import Task
import TestServerConfig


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


{-| `==` on the response's metadata and a copy written as a record literal, and `==` on their `Hashed`.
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
