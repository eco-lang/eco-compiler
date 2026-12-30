module JsonValueFormsTest exposing (main)

{-| Cases in which a `Json.Encode.Value` has to behave as JavaScript's does, some built by the
parser and some by `Json.Encode`.

eco has its own representation of a Value natively, so what comes for free from a JavaScript object
has to be done on purpose there. The rows check that:

  - a `__proto__` key is an ordinary key when parsed, and is dropped by `Encode.object`, since
    JavaScript assigns it to the prototype;
  - a lone surrogate is kept in a key, as it is in a String;
  - `-0` survives `Decode.float`, seen as `1 / x`, and is written as `0`;
  - NaN and the infinities encode as `null`;
  - `""` works as a String Value, an object key and a field name;
  - parsed and built Values pass unchanged through a decoder, with the keys that are array indexes
    written first;
  - built Values can be decoded by index and by field;
  - `Debug.toString` prints a Value as `<internals>`.

-}

-- CHECK: proto parsed: "{\"__proto__\":1,\"a\":2}"
-- CHECK: proto encoded: "{\"a\":2}"
-- CHECK: lone surrogate key: "{\"\\ud800\":1,\"\\udc00x\":2}"
-- CHECK: negative zero: "-Infinity"
-- CHECK: negative zero encoded: "[0,0]"
-- CHECK: not finite: "[null,null,null,1.5]"
-- CHECK: empty string value: "\"\""
-- CHECK: empty string key: "{\"\":\"\"}"
-- CHECK: empty string field: "Ok \"\""
-- CHECK: parsed round trip: "[1,{\"0\":true,\"k\":[null]},\"s\",-2.5]"
-- CHECK: built round trip: "{\"1\":[],\"b\":{\"c\":\"d\"},\"a\":-0.5}"
-- CHECK: decode built: "Ok (3,\"x\")"
-- CHECK: char encoded: "[\"a\",1]"
-- CHECK: debug toString: "<internals>"
-- CHECK: index on built: "Ok 20"

import ConformanceHelp exposing (logAll, worker)
import Json.Decode as D
import Json.Encode as E


{-| Returns `text` parsed to a Value and written again without spaces, or the error if it does not
parse.
-}
roundTrip : String -> String
roundTrip text =
    case D.decodeString D.value text of
        Ok v ->
            E.encode 0 v

        Err e ->
            D.errorToString e


{-| Logs the rows.
-}
report : ()
report =
    let
        built =
            E.object [ ( "b", E.object [ ( "c", E.string "d" ) ] ), ( "a", E.float -0.5 ), ( "1", E.list E.int [] ) ]
    in
    logAll
        [ ( "proto parsed", roundTrip "{\"__proto__\":1,\"a\":2}" )
        , ( "proto encoded", E.encode 0 (E.object [ ( "__proto__", E.int 1 ), ( "a", E.int 2 ) ]) )
        , ( "lone surrogate key", roundTrip "{\"\\ud800\":1,\"\\udc00x\":2}" )
        , ( "negative zero"
          , D.decodeString D.float "-0"
                |> Result.map (\x -> String.fromFloat (1 / x))
                |> Result.withDefault "err"
          )
        , ( "negative zero encoded", E.encode 0 (E.list E.float [ negate 0, 0 ]) )
        , ( "not finite", E.encode 0 (E.list E.float [ 0 / 0, 1 / 0, -1 / 0, 1.5 ]) )
        , ( "empty string value", E.encode 0 (E.string "") )
        , ( "empty string key", E.encode 0 (E.object [ ( "", E.string "" ) ]) )
        , ( "empty string field", Debug.toString (D.decodeString (D.field "" D.string) "{\"a\":\"x\",\"\":\"\"}") )
        , ( "parsed round trip", roundTrip " [ 1 , { \"k\" : [ null ] , \"0\" : true } , \"s\" , -2.5 ] " )
        , ( "built round trip", D.decodeValue D.value built |> Result.map (E.encode 0) |> Result.withDefault "err" )
        , ( "decode built", Debug.toString (D.decodeValue (D.map2 Tuple.pair (D.index 0 D.int) (D.index 1 D.string)) (E.list identity [ E.int 3, E.string "x" ])) )
        , ( "char encoded", E.encode 0 (E.list identity [ E.string (String.fromChar 'a'), E.int 1 ]) )
        , ( "debug toString", Debug.toString built )
        , ( "index on built", Debug.toString (D.decodeValue (D.at [ "x", "y" ] D.int) (E.object [ ( "x", E.object [ ( "y", E.int 20 ) ] ) ])) )
        ]


main : Program () () ()
main =
    worker report
