module U1 exposing (..)

import Array
import Dict
import Json.Encode as E
import Json.Auto as Auto
import Json.Decode as D


u20 : Int -> String
u20 n =
    E.encode 0 (Auto.encode (n))


all : Int -> String
all n =
    String.concat [ ".", u20 n ]
