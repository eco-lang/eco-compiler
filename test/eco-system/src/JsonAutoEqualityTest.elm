module JsonAutoEqualityTest exposing (main)

{-| Checks `==` and the value hash on _JSON views_. `Json.Auto.encode` of a value whose JSON is an
array or object gives a view, which holds the typed value itself. A view must equal, and hash like,
the Value its mapping describes, whichever way that Value was made; otherwise equal JSON would
compare as different, or be kept twice in a hashed set.

  - `table`: each row of `rows` holds two Values and whether they are equal, checked in both orders.
    For a pair that is equal, a `SeqSet` of both sides must have one entry: `SeqSet` is a hashed
    set, so a hash mismatch would keep two. Views of different types are equal when they map to the
    same JSON, while `Dynamic`s of those same values are not.
  - `failures`: the names of the rows that fail.
  - `property`: 200 records generated from a fixed seed each equal, and hash like, their own parsed
    text, and an encoded Int or Maybe held in a record field equals its parsed text.

Each line prints the same on every backend. In JavaScript, where `Json.Auto.isSupported` is False,
`encode` gives the same object for every value, so the checks are skipped.

-}

-- CHECK: table: True
-- CHECK: failures: []
-- CHECK: property: True

import Dict exposing (Dict)
import Dynamic
import Json.Auto
import Json.Decode as D
import Json.Encode as E
import SeqSet
import Set
import System
import Task


{-| A type whose constructors have no arguments.
-}
type Colour
    = Red
    | Green


{-| A type with constructors of one and of two arguments.
-}
type Shape
    = Circle Float
    | Rect Int Int


{-| The record the property check generates.
-}
type alias Item =
    { id : Int, label : Maybe String, scores : List Float, shape : Shape, extra : Dict String Int }


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Parses JSON text. Text that does not parse gives a String that says so.
-}
parse : String -> E.Value
parse s =
    D.decodeString D.value s |> Result.withDefault (E.string ("parse failed: " ++ s))


{-| A short name for `Json.Auto.encode`.
-}
enc : a -> E.Value
enc =
    Json.Auto.encode


{-| A row of the table: its name, the two sides, and whether they are equal.
-}
type alias Row =
    ( String, ( E.Value, E.Value ), Bool )


{-| Returns whether the sides of a row compare as expected in both orders and, when they should be
equal, count as one entry of a `SeqSet`.
-}
rowHolds : Row -> Bool
rowHolds ( _, ( a, b ), expected ) =
    (a == b) == expected
        && (b == a) == expected
        && (not expected || SeqSet.size (SeqSet.fromList [ a, b ]) == 1)


{-| A `Nothing` whose payload type cannot be null in JSON, so it maps to `null`.
-}
nothingInt : Maybe Int
nothingInt =
    Nothing


{-| A nested Maybe that maps to `[null]`.
-}
justNothing : Maybe (Maybe Int)
justNothing =
    Just Nothing


{-| The outer `Nothing` of a nested Maybe, which maps to `[]`.
-}
nothingMM : Maybe (Maybe Int)
nothingMM =
    Nothing


{-| A record with a part that has no JSON, for which the mapping writes a sentinel object.
-}
withCmd : { a : Int, c : Cmd () }
withCmd =
    { a = 1, c = Cmd.none }


{-| A tuple with the same JSON as `list12`.
-}
pair : ( Int, Int )
pair =
    ( 1, 2 )


{-| A list with the same JSON as `pair`.
-}
list12 : List Int
list12 =
    [ 1, 2 ]


{-| The rows of the table.
-}
rows : List Row
rows =
    [ ( "member order", ( enc { a = 1 + zero, b = "x" }, parse "{\"b\":\"x\",\"a\":1}" ), True )
    , ( "number forms", ( enc { x = 1 + zero }, parse "{\"x\":1.0}" ), True )
    , ( "null is not absence", ( enc { a = 1 + zero, b = nothingInt }, parse "{\"a\":1}" ), False )
    , ( "nothing is null", ( enc { a = 1 + zero, b = nothingInt }, parse "{\"a\":1,\"b\":null}" ), True )
    , ( "char", ( enc 'a', E.string "a" ), True )
    , ( "nan field", ( enc { f = 0 / 0 }, parse "{\"f\":null}" ), True )
    , ( "tuple", ( enc pair, E.list E.int [ 1, 2 ] ), True )
    , ( "tuple list views", ( enc pair, enc list12 ), True )
    , ( "set", ( enc (Set.fromList [ 2, 1 + zero ]), parse "[1,2]" ), True )
    , ( "member names", ( enc { a = 1 + zero }, parse "{\"a\":1,\"b\":2}" ), False )
    , ( "nullary", ( enc Red, parse "{\"tag\":\"Red\"}" ), True )
    , ( "nullary not string", ( enc Green, E.string "Green" ), False )
    , ( "one argument", ( enc (Circle 1.5), parse "{\"tag\":\"Circle\",\"contents\":1.5}" ), True )
    , ( "arguments", ( enc (Rect 1 2), parse "{\"contents\":[1,2],\"tag\":\"Rect\"}" ), True )
    , ( "maybe just just", ( enc (Just (Just (5 + zero))), parse "[5]" ), True )
    , ( "maybe just nothing", ( enc justNothing, parse "[null]" ), True )
    , ( "maybe nothing", ( enc nothingMM, parse "[]" ), True )
    , ( "nothing plain", ( enc nothingInt, E.null ), True )
    , ( "just plain", ( enc (Just True), E.bool True ), True )
    , ( "dict string keys", ( enc (Dict.fromList [ ( "a", 1 + zero ) ]), parse "{\"a\":1}" ), True )
    , ( "dict int keys", ( enc (Dict.fromList [ ( 1 + zero, "x" ) ]), parse "[[1,\"x\"]]" ), True )
    , ( "sentinel", ( enc withCmd, parse (E.encode 0 (enc withCmd)) ), True )
    , ( "value field", ( enc { inner = { v = enc { w = [ 1 + zero ] } } }, parse "{\"inner\":{\"v\":{\"w\":[1]}}}" ), True )
    , ( "infinity", ( enc { r = 1 / 0 }, parse "{\"r\":1e400}" ), True )
    ]


{-| A zero of type Int. Adding it to a literal makes that an Int rather than a `number`.
-}
zero : Int
zero =
    0



-- A small generator: a linear congruential sequence from a fixed seed.


{-| Returns the number after `s` in a linear congruential sequence.
-}
next : Int -> Int
next s =
    modBy 2147483647 (s * 48271)


{-| Generates a record from the seed `s0`, and returns it with the seed for the next one.
-}
item : Int -> ( Item, Int )
item s0 =
    let
        s1 =
            next s0

        s2 =
            next s1

        s3 =
            next s2

        s4 =
            next s3

        s5 =
            next s4

        n =
            modBy 5 s3

        scores =
            List.map (\i -> toFloat (modBy 1000 (s4 + i * 7919)) / 8) (List.range 1 n)

        keys =
            [ "10", "2", "x", "", "0" ]

        extra =
            Dict.fromList (List.indexedMap (\i k -> ( k, i * s5 )) (List.take (modBy 6 s5) keys))
    in
    ( { id = s1 - 1073741824
      , label =
            if modBy 3 s2 == 0 then
                Nothing

            else
                Just (String.fromInt s2)
      , scores = scores
      , shape =
            if modBy 2 s4 == 0 then
                Circle (toFloat s4 / 3)

            else
                Rect s4 (negate s5)
      , extra = extra
      }
    , s5
    )


{-| Generates `count` records from `seed`, in front of `acc`.
-}
items : Int -> Int -> List Item -> List Item
items count seed acc =
    if count == 0 then
        acc

    else
        let
            ( it, seed2 ) =
                item seed
        in
        items (count - 1) seed2 (it :: acc)


{-| Returns whether the view of `it` equals its parsed text in both orders, counts as one entry with
it in a `SeqSet`, and still equals it after another trip through text; and whether its `id` and
`label`, each encoded in a record field, equal their parsed text.
-}
itemHolds : Item -> Bool
itemHolds it =
    let
        view =
            enc it

        text =
            E.encode 0 view

        parsed =
            parse text
    in
    view == parsed
        && parsed == view
        && SeqSet.size (SeqSet.fromList [ view, parsed ]) == 1
        && parse (E.encode 0 parsed) == view
        && { v = enc it.id } == { v = parse (String.fromInt it.id) }
        && { v = enc it.label } == { v = parse (E.encode 0 (enc it.label)) }


{-| Runs the checks and logs their three lines.
-}
report : () -> ()
report () =
    let
        _ =
            Debug.log "table"
                (if Json.Auto.isSupported then
                    List.all rowHolds rows && (Dynamic.from pair /= Dynamic.from list12)

                 else
                    True
                )

        _ =
            Debug.log "failures"
                (if Json.Auto.isSupported then
                    List.filterMap
                        (\(( name, _, _ ) as r) ->
                            if rowHolds r then
                                Nothing

                            else
                                Just name
                        )
                        rows

                 else
                    []
                )

        _ =
            Debug.log "property"
                (if Json.Auto.isSupported then
                    List.all itemHolds (items 200 12345 [])

                 else
                    True
                )
    in
    ()
