module U2 exposing (..)

import Array
import Dict
import Json.Encode as E
import Json.Auto as Auto
import Json.Decode as D


u26 : Int -> String
u26 n =
    case D.decodeString Auto.decoder "1" of
        Ok q ->
            always "ok" [ q, n ]

        Err _ ->
            "err"


all : Int -> String
all n =
    String.concat [ ".", u26 n ]
