module JsonCodec exposing (decodeBook, encodeBook)

import Dict
import Json.Decode as D
import Json.Encode as E
import JsonT exposing (Book, Person, Role(..))


role : D.Decoder Role
role =
    D.field "kind" D.string
        |> D.andThen
            (\k ->
                case k of
                    "admin" ->
                        D.succeed Admin

                    "user" ->
                        D.map User (D.field "id" D.int)

                    _ ->
                        D.fail ("bad role " ++ k)
            )


person : D.Decoder Person
person =
    D.map4 Person
        (D.field "name" D.string)
        (D.field "age" D.int)
        (D.field "tags" (D.list D.string))
        (D.field "role" role)


decodeBook : D.Decoder Book
decodeBook =
    D.map2 Book (D.field "people" (D.dict person)) (D.maybe (D.field "rev" D.int))


encodeRole : Role -> E.Value
encodeRole r =
    case r of
        Admin ->
            E.object [ ( "kind", E.string "admin" ) ]

        User n ->
            E.object [ ( "kind", E.string "user" ), ( "id", E.int n ) ]


encodePerson : Person -> E.Value
encodePerson p =
    E.object
        [ ( "name", E.string p.name )
        , ( "age", E.int p.age )
        , ( "tags", E.list E.string p.tags )
        , ( "role", encodeRole p.role )
        ]


encodeBook : Book -> E.Value
encodeBook b =
    E.object
        [ ( "people", E.object (List.map (\( k, v ) -> ( k, encodePerson v )) (Dict.toList b.people)) )
        , ( "rev", Maybe.withDefault E.null (Maybe.map E.int b.rev) )
        ]
