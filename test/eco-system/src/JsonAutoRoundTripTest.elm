module JsonAutoRoundTripTest exposing (main)

{-| Checks `Json.Auto`, which derives JSON encoders and decoders from the types the compiler knows.
An error in the derivation would write JSON of the wrong shape, or read a value back wrongly,
without any type error.

  - `scalars`, `records`, `customs`, `maybe` and `containers`: `encode` writes each kind of type as
    `Json.Auto` documents, and `decoder` reads values back, from the Value in memory, from text, or
    both.
  - `nan`: a NaN is written as null.
  - `unencodable`: a part without JSON is written as a sentinel object, and decoding text at a type
    with such a part fails.
  - `other type`: a Value decoded at a different type than it was encoded at is converted.
  - `handwritten decoders`: ordinary `Json.Decode` decoders read what `encode` gives.
  - `inside values`: encoded values can be parts of `Json.Encode` values, and the other way round.
  - `errors`: a failure names the path, the missing field or the expected type.
  - `optimised forms`: values of types that the compiler can store in special forms are read and
    built rightly.
  - `recursive`: a recursive type is written and read back.

Each line prints True on every backend. Where `Json.Auto.isSupported` is True these are the checks
made. In JavaScript, where it is False, some lines check the answers of the stubs, and the others
check nothing.

-}

-- CHECK: scalars: True
-- CHECK: records: True
-- CHECK: customs: True
-- CHECK: maybe: True
-- CHECK: containers: True
-- CHECK: nan: True
-- CHECK: unencodable: True
-- CHECK: other type: True
-- CHECK: handwritten decoders: True
-- CHECK: inside values: True
-- CHECK: errors: True
-- CHECK: recursive: True
-- CHECK: optimised forms: True

import Array exposing (Array)
import Bytes exposing (Bytes)
import Bytes.Encode
import Dict exposing (Dict)
import Json.Auto
import Json.Decode as D
import Json.Encode as E
import Set exposing (Set)
import System
import Task


{-| A type with constructors of one, two and no arguments.
-}
type Shape
    = Circle Float
    | Rect Int Int
    | Dot


{-| A record with a Maybe field, which may be missing from the JSON.
-}
type alias Person =
    { name : String, age : Int, email : Maybe String, tags : List String }


{-| A record with one of the fields of `Person`.
-}
type alias Subset =
    { name : String }


{-| A record with a part that has no JSON.
-}
type alias WithBytes =
    { a : Int, b : Bytes }


{-| A recursive type.
-}
type Tree
    = Leaf
    | Node Tree Int Tree


{-| A type the compiler can store as its bare argument, with no constructor object, when nothing
requires the plain form. It is also used outside Json.Auto.
-}
type UserId
    = UserId Int


{-| A type the compiler can store as a tagged union when nothing requires the plain form. It is also
used outside Json.Auto.
-}
type Msg
    = Click
    | Named String
    | Moved Int Int


{-| A record that holds the types with special forms. Its `nick` is a Maybe the compiler can store
as a nullable field.
-}
type alias Account =
    { id : UserId, nick : Maybe String, last : Msg, history : List Msg }


{-| Two accounts, which differ in whether `nick` is present and in the constructors of `Msg` they
use.
-}
accounts : List Account
accounts =
    [ { id = UserId 1, nick = Just "ada", last = Named "x", history = [ Click, Moved 1 2, Named "y" ] }
    , { id = UserId 2, nick = Nothing, last = Click, history = [] }
    ]


{-| Returns a text for a message. This is a use of `Msg` outside Json.Auto.
-}
describeMsg : Msg -> String
describeMsg m =
    case m of
        Click ->
            "click"

        Named n ->
            "named " ++ n

        Moved x y ->
            "moved " ++ String.fromInt (x + y)


{-| Returns the number in a `UserId`. This is a use of the type outside Json.Auto.
-}
userIdValue : UserId -> Int
userIdValue (UserId n) =
    n


{-| Returns whether a value of this type survives `encode` and `decoder`, both from the Value in
memory and from its text.
-}
roundTripAccounts : List Account -> Bool
roundTripAccounts v =
    D.decodeValue Json.Auto.decoder (Json.Auto.encode v) == Ok v && D.decodeString Json.Auto.decoder (text v) == Ok v


{-| A person without an email address.
-}
ada : Person
ada =
    { name = "Ada", age = 36, email = Nothing, tags = [ "x", "y" ] }


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Runs `native` where Json.Auto is supported, which includes the JVM, and `js` where it is not.
-}
both : (() -> Bool) -> (() -> Bool) -> Bool
both native js =
    if Json.Auto.isSupported then
        native ()

    else
        js ()


{-| Returns the JSON text that `Json.Auto` gives for a value.
-}
text : a -> String
text v =
    E.encode 0 (Json.Auto.encode v)


{-| A zero of type Int. Adding it to a literal makes that an Int rather than a `number`.
-}
tIntZero : Int
tIntZero =
    0


{-| Returns the JSON text of an Int. A literal argument is then an Int.
-}
tInt : Int -> String
tInt =
    text


{-| Returns the JSON text of a Float.
-}
tFloat : Float -> String
tFloat =
    text


{-| Returns its argument. It makes a list of literals a `List Int`.
-}
ints : List Int -> List Int
ints =
    identity


{-| Builds a pair, and makes a literal first component an Int.
-}
pairIS : Int -> String -> ( Int, String )
pairIS =
    Tuple.pair


{-| A `Nothing` whose payload type cannot be null in JSON, so it is written as `null`.
-}
nothingInt : Maybe Int
nothingInt =
    Nothing


{-| A nested Maybe that is written as `[null]`.
-}
justNothing : Maybe (Maybe Int)
justNothing =
    Just Nothing


{-| A value of a type from elm/core that is written like a custom type.
-}
okInt : Result String Int
okInt =
    Ok 1


{-| A record with one part that has JSON and one that has not.
-}
withCmd : { a : Int, c : Cmd () }
withCmd =
    { a = 1, c = Cmd.none }


{-| A value that has no JSON.
-}
noCmd : Cmd ()
noCmd =
    Cmd.none


{-| Returns whether `s` is the text of the object written for a value without JSON, and contains
`part`, which is meant to be the name of its type.
-}
isSentinel : String -> String -> Bool
isSentinel part s =
    String.startsWith "{\"$eco\":\"Json.Auto cannot encode " s && String.contains part s


{-| The text of what `encode` gives for any value in JavaScript.
-}
stub : String
stub =
    "{\"$eco\":\"Json.Auto.encode is supported only in native builds\"}"


{-| Returns whether a value of this type survives `encode` and `decoder`, both from the Value in
memory and from its text.
-}
roundTripInt : Int -> Bool
roundTripInt v =
    D.decodeValue Json.Auto.decoder (Json.Auto.encode v) == Ok v && D.decodeString Json.Auto.decoder (text v) == Ok v


{-| Returns whether a value of this type survives `encode` and `decoder`, both from the Value in
memory and from its text.
-}
roundTripPerson : Person -> Bool
roundTripPerson v =
    D.decodeValue Json.Auto.decoder (Json.Auto.encode v) == Ok v && D.decodeString Json.Auto.decoder (text v) == Ok v


{-| Returns whether a value of this type survives `encode` and `decoder`, both from the Value in
memory and from its text.
-}
roundTripShape : Shape -> Bool
roundTripShape v =
    D.decodeValue Json.Auto.decoder (Json.Auto.encode v) == Ok v && D.decodeString Json.Auto.decoder (text v) == Ok v


{-| Returns whether a value of this type survives `encode` and `decoder`, both from the Value in
memory and from its text.
-}
roundTripMM : Maybe (Maybe Int) -> Bool
roundTripMM v =
    D.decodeValue Json.Auto.decoder (Json.Auto.encode v) == Ok v && D.decodeString Json.Auto.decoder (text v) == Ok v


{-| Returns whether a value of this type survives `encode` and `decoder`, both from the Value in
memory and from its text.
-}
roundTripTree : Tree -> Bool
roundTripTree v =
    D.decodeValue Json.Auto.decoder (Json.Auto.encode v) == Ok v && D.decodeString Json.Auto.decoder (text v) == Ok v


{-| Decodes JSON text as a String.
-}
decodeString : String -> Result D.Error String
decodeString s =
    D.decodeString Json.Auto.decoder s


{-| Decodes JSON text as a Char.
-}
decodeChar : String -> Result D.Error Char
decodeChar s =
    D.decodeString Json.Auto.decoder s


{-| Decodes JSON text as a Float.
-}
decodeFloat : String -> Result D.Error Float
decodeFloat s =
    D.decodeString Json.Auto.decoder s


{-| Decodes JSON text as `()`.
-}
decodeUnit : String -> Result D.Error ()
decodeUnit s =
    D.decodeString Json.Auto.decoder s


{-| Decodes JSON text as an Array, a Set, and Dicts with String and with Int keys.
-}
decodeContainers : String -> Result D.Error ( Array Int, Set String, ( Dict String Int, Dict Int String ) )
decodeContainers s =
    D.decodeString Json.Auto.decoder s


{-| Decodes a Value as a `Subset`.
-}
decodeSubset : E.Value -> Result D.Error Subset
decodeSubset v =
    D.decodeValue Json.Auto.decoder v


{-| Decodes a Value as an Array of Ints.
-}
decodeArrayOfInts : E.Value -> Result D.Error (Array Int)
decodeArrayOfInts v =
    D.decodeValue Json.Auto.decoder v


{-| Decodes JSON text at a type with a part that has no JSON, which is meant to fail.
-}
decodeWithBytes : String -> Result D.Error WithBytes
decodeWithBytes s =
    D.decodeString Json.Auto.decoder s


{-| Decodes JSON text as a `Person`.
-}
decodePerson : String -> Result D.Error Person
decodePerson s =
    D.decodeString Json.Auto.decoder s


{-| Returns whether `r` is an error whose message contains `fragment`.
-}
isErrWith : String -> Result D.Error a -> Bool
isErrWith fragment r =
    case r of
        Err e ->
            String.contains fragment (D.errorToString e)

        Ok _ ->
            False


{-| Runs the checks and logs one line for each group.
-}
report : () -> ()
report () =
    let
        _ =
            Debug.log "scalars"
                (both
                    (\_ ->
                        (tInt 5 == "5")
                            && (tFloat 1.5 == "1.5")
                            && (text "hi" == "\"hi\"")
                            && (text True == "true")
                            && (text 'c' == "\"c\"")
                            && (text () == "null")
                            && roundTripInt 42
                            && roundTripInt -7
                            && (decodeString "\"\\ud83d\"" == Ok (String.fromChar (Char.fromCode 0xD83D)))
                            && (decodeChar "\"\u{1F600}\"" == Ok '\u{1F600}')
                            && (decodeFloat "3" == Ok 3)
                            && (decodeUnit "null" == Ok ())
                    )
                    (\_ -> tInt 5 == stub && not Json.Auto.isSupported)
                )

        _ =
            Debug.log "records"
                (both
                    (\_ ->
                        (text ada == "{\"age\":36,\"email\":null,\"name\":\"Ada\",\"tags\":[\"x\",\"y\"]}")
                            && roundTripPerson ada
                            && roundTripPerson { ada | email = Just "a@b" }
                            -- a missing Maybe field decodes as Nothing; extra fields are ignored
                            && (decodePerson "{\"name\":\"B\",\"age\":1,\"tags\":[],\"extra\":0}" == Ok { name = "B", age = 1, email = Nothing, tags = [] })
                    )
                    (\_ -> text ada == stub)
                )

        _ =
            Debug.log "customs"
                (both
                    (\_ ->
                        (text (Circle 1.5) == "{\"tag\":\"Circle\",\"contents\":1.5}")
                            && (text (Rect 1 2) == "{\"tag\":\"Rect\",\"contents\":[1,2]}")
                            && (text Dot == "{\"tag\":\"Dot\"}")
                            && (text okInt == "{\"tag\":\"Ok\",\"contents\":1}")
                            && (text LT == "{\"tag\":\"LT\"}")
                            && List.all roundTripShape [ Circle 1.5, Rect 1 2, Dot ]
                    )
                    (\_ -> text Dot == stub)
                )

        nothingMM : Maybe (Maybe Int)
        nothingMM =
            Nothing

        _ =
            Debug.log "maybe"
                (both
                    (\_ ->
                        (text (Just (Just (5 + tIntZero))) == "[5]")
                            && (text justNothing == "[null]")
                            && (text nothingMM == "[]")
                            && (text (Just (5 + tIntZero)) == "5")
                            && (text nothingInt == "null")
                            && List.all roundTripMM [ Just (Just 5), Just Nothing, Nothing ]
                    )
                    (\_ -> text nothingMM == stub)
                )

        _ =
            Debug.log "containers"
                (both
                    (\_ ->
                        (text (ints [ 1, 2 ]) == "[1,2]")
                            && (text (Array.fromList (ints [ 3 ])) == "[3]")
                            && (text (pairIS 1 "a") == "[1,\"a\"]")
                            && (text ( tIntZero + 1, "a", True ) == "[1,\"a\",true]")
                            && (text (Set.fromList (ints [ 2, 1 ])) == "[1,2]")
                            && (text (Dict.fromList [ ( "b", tIntZero + 1 ), ( "a", 2 ) ]) == "{\"a\":2,\"b\":1}")
                            && (text (Dict.fromList [ pairIS 2 "x", pairIS 1 "y" ]) == "[[1,\"y\"],[2,\"x\"]]")
                            && (decodeContainers "[[1,2],[\"b\",\"a\",\"b\"],[{\"10\":1,\"2\":2},[[5,\"v\"]]]]"
                                    == Ok ( Array.fromList [ 1, 2 ], Set.fromList [ "a", "b" ], ( Dict.fromList [ ( "10", 1 ), ( "2", 2 ) ], Dict.fromList [ ( 5, "v" ) ] ) )
                               )
                    )
                    (\_ -> text (ints [ 1 ]) == stub)
                )

        _ =
            Debug.log "nan"
                (both
                    (\_ -> (Json.Auto.encode (0 / 0) == E.null) && (text { f = 0 / 0 } == "{\"f\":null}"))
                    (\_ -> True)
                )

        _ =
            Debug.log "unencodable"
                (both
                    (\_ ->
                        isSentinel "Cmd" (text noCmd)
                            && String.startsWith "{\"a\":1,\"c\":{\"$eco\":\"Json.Auto cannot encode " (text withCmd)
                            && isSentinel "Bytes" (text (Bytes.Encode.encode (Bytes.Encode.unsignedInt8 1)))
                            && (Json.Auto.encode noCmd == Json.Auto.encode noCmd)
                            && isErrWith "Json.Auto cannot decode" (decodeWithBytes "{\"a\":1,\"b\":{}}")
                    )
                    (\_ -> isErrWith "supported only in native builds" (decodeWithBytes "{}"))
                )

        _ =
            Debug.log "other type"
                (both
                    (\_ ->
                        (decodeSubset (Json.Auto.encode ada) == Ok { name = "Ada" })
                            && (decodeArrayOfInts (Json.Auto.encode (ints [ 4, 5 ])) == Ok (Array.fromList [ 4, 5 ]))
                            && (decodeArrayOfInts (E.list E.int [ 6 ]) == Ok (Array.fromList [ 6 ]))
                    )
                    (\_ -> True)
                )

        _ =
            Debug.log "handwritten decoders"
                (both
                    (\_ ->
                        (D.decodeValue (D.field "name" D.string) (Json.Auto.encode ada) == Ok "Ada")
                            && (D.decodeValue (D.at [ "tags" ] (D.list D.string)) (Json.Auto.encode ada) == Ok [ "x", "y" ])
                            && (D.decodeValue (D.index 1 D.int) (Json.Auto.encode (ints [ 7, 8 ])) == Ok 8)
                            && (D.decodeValue (D.keyValuePairs D.int) (Json.Auto.encode (Dict.fromList [ ( "k", tIntZero + 1 ) ])) == Ok [ ( "k", 1 ) ])
                            && (D.decodeValue (D.field "contents" (D.index 0 D.int)) (Json.Auto.encode (Rect 3 4)) == Ok 3)
                            && (D.decodeValue D.value (Json.Auto.encode ada) == Ok (Json.Auto.encode ada))
                            && (Debug.toString (Json.Auto.encode ada) == "<internals>")
                            && (D.decodeValue (D.index 1 D.string) (Json.Auto.encode (pairIS 4 "four")) == Ok "four")
                            && (D.decodeValue (D.dict D.int) (Json.Auto.encode (Dict.fromList [ ( "b", tIntZero + 2 ), ( "a", 1 ) ])) == Ok (Dict.fromList [ ( "a", 1 ), ( "b", 2 ) ]))
                            && (D.decodeValue (D.list (D.index 0 D.int)) (Json.Auto.encode (Dict.fromList [ pairIS 9 "x" ])) == Ok [ 9 ])
                            && (D.decodeValue (D.list D.int) (Json.Auto.encode (Set.fromList (ints [ 3, 1 ]))) == Ok [ 1, 3 ])
                            && (D.decodeValue (D.array D.int) (Json.Auto.encode (Array.fromList (ints [ 5, 6 ]))) == Ok (Array.fromList [ 5, 6 ]))
                            && (D.decodeValue (D.list (D.nullable D.int)) (Json.Auto.encode justNothing) == Ok [ Nothing ])
                            && (D.decodeValue (D.field "contents" (D.list D.int)) (Json.Auto.encode (Rect 1 2)) == Ok [ 1, 2 ])
                            && isErrWith "Expecting an INT" (D.decodeValue (D.field "name" D.int) (Json.Auto.encode ada))
                    )
                    (\_ -> True)
                )

        _ =
            Debug.log "inside values"
                (both
                    (\_ ->
                        (E.encode 0 (E.list identity [ Json.Auto.encode ( tIntZero + 1, tIntZero + 2 ), E.int 3 ]) == "[[1,2],3]")
                            && (E.encode 0 (E.object [ ( "p", Json.Auto.encode { x = tIntZero + 1 } ) ]) == "{\"p\":{\"x\":1}}")
                            && (E.encode 2 (Json.Auto.encode { x = ints [ 1 ] }) == "{\n  \"x\": [\n    1\n  ]\n}")
                            && (text { v = E.int 5 } == "{\"v\":5}")
                    )
                    (\_ -> True)
                )

        _ =
            Debug.log "errors"
                (both
                    (\_ ->
                        isErrWith "json.tags[1]" (decodePerson "{\"name\":\"B\",\"age\":1,\"tags\":[\"a\",2]}")
                            && isErrWith "field named `age`" (decodePerson "{\"name\":\"B\",\"tags\":[]}")
                            && isErrWith "Expecting a STRING" (decodeString "5")
                    )
                    (\_ -> True)
                )

        _ =
            Debug.log "optimised forms"
                (both
                    (\_ ->
                        roundTripAccounts accounts
                            -- uses outside Json.Auto, meant to leave their types unpinned
                            && (List.map (.last >> describeMsg) accounts == [ "named x", "click" ])
                            && (List.map (.id >> userIdValue) accounts == [ 1, 2 ])
                            && (List.filterMap .nick accounts == [ "ada" ])
                            && (case D.decodeString Json.Auto.decoder (text accounts) of
                                    Ok decoded ->
                                        List.map (.history >> List.map describeMsg) decoded == [ [ "click", "moved 3", "named y" ], [] ]

                                    Err _ ->
                                        False
                               )
                    )
                    (\_ -> True)
                )

        tree : Tree
        tree =
            Node (Node Leaf 1 Leaf) 2 (Node Leaf 3 (Node Leaf 4 Leaf))

        _ =
            Debug.log "recursive"
                (both
                    (\_ ->
                        roundTripTree tree
                            && (text (Node Leaf 1 Leaf) == "{\"tag\":\"Node\",\"contents\":[{\"tag\":\"Leaf\"},1,{\"tag\":\"Leaf\"}]}")
                    )
                    (\_ -> True)
                )
    in
    ()
