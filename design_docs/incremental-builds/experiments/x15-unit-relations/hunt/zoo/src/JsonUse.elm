module JsonUse exposing (results)

import Dict
import Json.Decode as D
import Json.Encode as E
import JsonCodec
import JsonT exposing (Book, Role(..))


book : Int -> Book
book n =
    { people =
        Dict.fromList
            [ ( "a", { name = "Ann", age = n, tags = [ "x", "y" ], role = Admin } )
            , ( "b", { name = "Bob", age = n * 2, tags = [], role = User n } )
            ]
    , rev = Just n
    }


results : Int -> List String
results n =
    let
        text =
            E.encode 0 (JsonCodec.encodeBook (book n))
    in
    [ text
    , case D.decodeString JsonCodec.decodeBook text of
        Ok b ->
            String.fromInt (Dict.foldl (\_ p k -> k + p.age) 0 b.people)

        Err e ->
            D.errorToString e
    ]
