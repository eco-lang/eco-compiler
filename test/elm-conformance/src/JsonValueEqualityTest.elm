module JsonValueEqualityTest exposing (main)

{-| `==` on `Json.Encode.Value`s, for Values where JavaScript and eco give the same answer,
whichever of `Json.Encode` and the parser built them.

Natively two Values are equal when they are the same JSON: numbers compare mathematically
(`Encode.int 1 == Encode.float 1.0`, `0 == -0`), and an object's members may be in any order. The
risk is that a Value made by the encoder and one made by the parser are held differently and so
compare as different. Many of the rows compare the one with the other, also inside a record, a list
and a tuple, and some of the pairs are unequal.

JavaScript compares objects from one side only, so it can answer differently for Values of different
shapes (other kinds, member names or lengths). Such cases, and ones with NaN and an Int beyond
2^53, are in test/eco-divergence/src/JsonValueEqualityDivergenceTest.elm.

-}

-- CHECK: int float: "True"
-- CHECK: zero negative zero: "True"
-- CHECK: int float different: "False"
-- CHECK: number string: "False"
-- CHECK: bool null: "False"
-- CHECK: objects reordered: "True"
-- CHECK: objects reordered differ: "False"
-- CHECK: parsed built: "True"
-- CHECK: parsed reordered: "True"
-- CHECK: parsed float int: "True"
-- CHECK: nested differ: "False"
-- CHECK: nested equal: "True"
-- CHECK: in record: "True"
-- CHECK: in list: "True"
-- CHECK: in tuple differ: "False"
-- CHECK: empty string: "True"
-- CHECK: null null: "True"
-- CHECK: list parsed: "True"
-- CHECK: list order: "False"
-- CHECK: array built: "True"
-- CHECK: dict built: "True"

import Array
import ConformanceHelp exposing (logAll, worker)
import Dict
import Json.Decode as D
import Json.Encode as E


{-| Returns the Value that `text` parses to, or a String Value saying that it did not parse.
-}
parse : String -> E.Value
parse text =
    D.decodeString D.value text |> Result.withDefault (E.string "parse failed")


{-| Returns `b` as text, as `logAll` takes Strings.
-}
yes : Bool -> String
yes b =
    if b then
        "True"

    else
        "False"


{-| Logs the answer for each pair of Values.
-}
report : ()
report =
    logAll
        [ ( "int float", yes (E.int 1 == E.float 1.0) )
        , ( "zero negative zero", yes (E.float 0 == E.float (negate 0)) )
        , ( "int float different", yes (E.int 1 == E.float 1.5) )
        , ( "number string", yes (E.int 12 == E.string "12") )
        , ( "bool null", yes (E.bool False == E.null) )
        , ( "objects reordered", yes (E.object [ ( "a", E.int 1 ), ( "b", E.int 2 ) ] == E.object [ ( "b", E.int 2 ), ( "a", E.int 1 ) ]) )
        , ( "objects reordered differ", yes (E.object [ ( "a", E.int 1 ), ( "b", E.int 2 ) ] == E.object [ ( "b", E.int 1 ), ( "a", E.int 2 ) ]) )
        , ( "parsed built", yes (parse "{\"a\":[1,2],\"b\":\"x\"}" == E.object [ ( "a", E.list E.int [ 1, 2 ] ), ( "b", E.string "x" ) ]) )
        , ( "parsed reordered", yes (parse "{\"b\":2,\"a\":1}" == parse "{\"a\":1,\"b\":2}") )
        , ( "parsed float int", yes (parse "1.0" == parse "1") )
        , ( "nested differ", yes (parse "{\"a\":{\"b\":1}}" == parse "{\"a\":{\"b\":2}}") )
        , ( "nested equal", yes (parse "{\"a\":{\"b\":[1,{\"c\":null}]}}" == E.object [ ( "a", E.object [ ( "b", E.list identity [ E.int 1, E.object [ ( "c", E.null ) ] ] ) ] ) ]) )
        , ( "in record", yes ({ v = E.int 1, w = 2 } == { v = parse "1.0", w = 2 }) )
        , ( "in list", yes ([ E.null, E.bool True, E.string "s" ] == [ parse "null", parse "true", parse "\"s\"" ]) )
        , ( "in tuple differ", yes (( E.int 1, E.int 2 ) == ( parse "1", parse "3" )) )
        , ( "empty string", yes (E.string "" == parse "\"\"") )
        , ( "null null", yes (E.null == parse "null") )
        , ( "list parsed", yes (E.list E.float [ 1.5, 2 ] == parse "[1.5,2.0]") )
        , ( "list order", yes (E.list E.int [ 1, 2 ] == parse "[2,1]") )
        , ( "array built", yes (E.array E.int (Array.fromList [ 3, 4 ]) == E.list E.int [ 3, 4 ]) )
        , ( "dict built", yes (E.dict identity E.int (Dict.fromList [ ( "x", 1 ), ( "y", 2 ) ]) == parse "{\"y\":2,\"x\":1}") )
        ]


main : Program () () ()
main =
    worker report
