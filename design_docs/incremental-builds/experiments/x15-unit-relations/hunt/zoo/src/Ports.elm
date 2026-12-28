port module Ports exposing (..)

import Json.Encode as E


port sendInt : Int -> Cmd msg


port sendRec : { a : Int, b : List String } -> Cmd msg


port sendVal : E.Value -> Cmd msg


port recvInt : (Int -> msg) -> Sub msg


port recvPair : (( String, Maybe Float ) -> msg) -> Sub msg
