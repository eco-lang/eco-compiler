module JsonT exposing (..)

import Dict exposing (Dict)


type Role
    = Admin
    | User Int


type alias Person =
    { name : String, age : Int, tags : List String, role : Role }


type alias Book =
    { people : Dict String Person, rev : Maybe Int }
