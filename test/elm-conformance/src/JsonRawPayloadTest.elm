module JsonRawPayloadTest exposing (main)

{-| Json decoders that give Int, Float and Char values, with the results read by compiled code.

eco's native decoder carries each value in its own kind, raw for these three types, and does not box
it on the way. A combinator that lost the kind would give a wrong number or read one as a pointer.
The rows decode such values:

  - through `list`, `array`, `field`, `index`, `at`, `oneOf`, `map`, `andThen`, `keyValuePairs`,
    `dict`, `maybe` and `nullable`, and through `map2`, `map3` and `map8` with arguments of mixed
    types;
  - from `succeed` and `null`, called with their value and passed to `List.map` as functions;
  - with `decodeValue`, from Values that `Json.Encode` built.

Among what is not tested: `map4` to `map7`.

The expected values are recorded from Elm on node.

-}

-- CHECK-DAG: fail: "err"
-- CHECK-DAG: head-int: "ok 10"
-- CHECK-DAG: sum-floats: "ok 0.75"
-- CHECK-DAG: sum-ints: "ok 10"
-- CHECK-DAG: decodevalue-int-list: "ok 1,2"
-- CHECK-DAG: decodevalue-float: "ok 3.5"
-- CHECK-DAG: decodevalue-list: "ok 7,8,9"
-- CHECK-DAG: null-values: "ok 1.5"
-- CHECK-DAG: succeed-values: "ok 8"
-- CHECK-DAG: null-int: "ok 77"
-- CHECK-DAG: succeed-char: "ok 107"
-- CHECK-DAG: succeed-float: "ok 0.5,0.5"
-- CHECK-DAG: succeed-int: "ok 5"
-- CHECK-DAG: nullable-float: "ok -1,2.5"
-- CHECK-DAG: maybe-int: "ok 1,-1,3"
-- CHECK-DAG: dict-int: "ok a=1,b=2"
-- CHECK-DAG: kv-float: "ok x=0.5"
-- CHECK-DAG: kv-int: "ok a=1,b=2"
-- CHECK-DAG: andthen-int: "ok 3,6"
-- CHECK-DAG: map8-record: "ok 1 2.5 s -4 0.125 65 T 9007199254740"
-- CHECK-DAG: map3-mixed: "ok 1x1.5"
-- CHECK-DAG: map2-mixed: "ok 2.5"
-- CHECK-DAG: map-char: "ok 66"
-- CHECK-DAG: map-float-int: "ok 3"
-- CHECK-DAG: map-int: "ok 42"
-- CHECK-DAG: oneof-float: "ok 0.5"
-- CHECK-DAG: oneof-int: "ok 12"
-- CHECK-DAG: at-int: "ok -7"
-- CHECK-DAG: index-float: "ok 6.75"
-- CHECK-DAG: field-int: "ok 42"
-- CHECK-DAG: array-float: "ok 0.5"
-- CHECK-DAG: array-int: "ok 4,5,6"
-- CHECK-DAG: list-float: "ok 1.5,2,-0.25"
-- CHECK-DAG: list-int: "ok 1,-2,3"

import Array
import Dict
import Json.Decode as D
import Json.Encode as E


{-| Returns `ok` and the value as `f` writes it, or `err` for any decoding error.
-}
show : Result D.Error a -> (a -> String) -> String
show r f =
    case r of
        Ok v ->
            "ok " ++ f v

        Err _ ->
            "err"


{-| Returns the numbers separated by commas.
-}
ints : List Int -> String
ints =
    List.map String.fromInt >> String.join ","


{-| Returns the numbers separated by commas.
-}
floats : List Float -> String
floats =
    List.map String.fromFloat >> String.join ","


{-| What the `map8` row decodes: eight fields, raw and boxed ones mixed.
-}
type alias Rec =
    { a : Int, b : Float, c : String, d : Int, e : Float, f : Char, g : Bool, h : Int }


main : Program () () ()
main =
    let
        rec8 =
            D.map8 Rec
                (D.field "a" D.int)
                (D.field "b" D.float)
                (D.field "c" D.string)
                (D.field "d" D.int)
                (D.field "e" D.float)
                (D.field "f" (D.map Char.fromCode D.int))
                (D.field "g" D.bool)
                (D.field "h" D.int)

        recJson =
            """{"a":1,"b":2.5,"c":"s","d":-4,"e":0.125,"f":65,"g":true,"h":9007199254740}"""

        showRec r =
            String.join " "
                [ String.fromInt r.a, String.fromFloat r.b, r.c, String.fromInt r.d, String.fromFloat r.e, String.fromInt (Char.toCode r.f), if r.g then "T" else "F", String.fromInt r.h ]

        encoded =
            E.object [ ( "xs", E.list E.int [ 7, 8, 9 ] ), ( "f", E.float 3.5 ) ]

        entries =
            [ ( "list-int", show (D.decodeString (D.list D.int) "[1,-2,3]") ints )
            , ( "list-float", show (D.decodeString (D.list D.float) "[1.5,2,-0.25]") floats )
            , ( "array-int", show (D.decodeString (D.array D.int) "[4,5,6]") (Array.toList >> ints) )
            , ( "array-float", show (D.decodeString (D.array D.float) "[0.5]") (Array.toList >> floats) )
            , ( "field-int", show (D.decodeString (D.field "n" D.int) """{"n":42}""") String.fromInt )
            , ( "index-float", show (D.decodeString (D.index 1 D.float) "[0,6.75]") String.fromFloat )
            , ( "at-int", show (D.decodeString (D.at [ "a", "b" ] D.int) """{"a":{"b":-7}}""") String.fromInt )
            , ( "oneof-int", show (D.decodeString (D.oneOf [ D.string |> D.map String.length, D.int ]) "12") String.fromInt )
            , ( "oneof-float", show (D.decodeString (D.oneOf [ D.null 0.5, D.float ]) "null") String.fromFloat )
            , ( "map-int", show (D.decodeString (D.map (\n -> n * 2) D.int) "21") String.fromInt )
            , ( "map-float-int", show (D.decodeString (D.map round D.float) "2.6") String.fromInt )
            , ( "map-char", show (D.decodeString (D.map Char.fromCode D.int) "66") (Char.toCode >> String.fromInt) )
            , ( "map2-mixed", show (D.decodeString (D.map2 (\i f -> toFloat i + f) (D.index 0 D.int) (D.index 1 D.float)) "[2,0.5]") String.fromFloat )
            , ( "map3-mixed", show (D.decodeString (D.map3 (\i s f -> String.fromInt i ++ s ++ String.fromFloat f) (D.index 0 D.int) (D.index 1 D.string) (D.index 2 D.float)) """[1,"x",1.5]""") identity )
            , ( "map8-record", show (D.decodeString rec8 recJson) showRec )
            , ( "andthen-int", show (D.decodeString (D.field "k" D.int |> D.andThen (\k -> D.field "v" (D.list D.int) |> D.map (List.map ((*) k)))) """{"k":3,"v":[1,2]}""") ints )
            , ( "kv-int", show (D.decodeString (D.keyValuePairs D.int) """{"a":1,"b":2}""") (List.map (\( k, v ) -> k ++ "=" ++ String.fromInt v) >> String.join ",") )
            , ( "kv-float", show (D.decodeString (D.keyValuePairs D.float) """{"x":0.5}""") (List.map (\( k, v ) -> k ++ "=" ++ String.fromFloat v) >> String.join ",") )
            , ( "dict-int", show (D.decodeString (D.dict D.int) """{"b":2,"a":1}""") (Dict.toList >> List.map (\( k, v ) -> k ++ "=" ++ String.fromInt v) >> String.join ",") )
            , ( "maybe-int", show (D.decodeString (D.list (D.maybe D.int)) """[1,"x",3]""") (List.map (Maybe.withDefault -1) >> ints) )
            , ( "nullable-float", show (D.decodeString (D.list (D.nullable D.float)) "[null,2.5]") (List.map (Maybe.withDefault -1) >> floats) )
            , ( "succeed-int", show (D.decodeString (D.succeed 5) "null") String.fromInt )
            , ( "succeed-float", show (D.decodeString (D.list (D.succeed 0.5)) "[1,2]") floats )
            , ( "succeed-char", show (D.decodeString (D.succeed 'k') "0") (Char.toCode >> String.fromInt) )
            , ( "null-int", show (D.decodeString (D.null 77) "null") String.fromInt )
            , ( "succeed-values", show (D.decodeString (D.oneOf (List.map D.succeed [ 8, 9 ])) "0") String.fromInt )
            , ( "null-values", show (D.decodeString (D.oneOf (D.fail "no" :: List.map D.null [ 1.5 ])) "null") String.fromFloat )
            , ( "decodevalue-list", show (D.decodeValue (D.field "xs" (D.list D.int)) encoded) ints )
            , ( "decodevalue-float", show (D.decodeValue (D.field "f" D.float) encoded) String.fromFloat )
            , ( "decodevalue-int-list", show (D.decodeValue (D.list D.int) (E.list E.int [ 1, 2 ])) ints )
            , ( "sum-ints", show (D.decodeString (D.list D.int) "[1,2,3,4]") (List.sum >> String.fromInt) )
            , ( "sum-floats", show (D.decodeString (D.list D.float) "[0.5,0.25]") (List.sum >> String.fromFloat) )
            , ( "head-int", show (D.decodeString (D.list D.int) "[10,20]") (\xs -> case xs of
                                                                                     x :: _ -> String.fromInt x
                                                                                     [] -> "none") )
            , ( "fail", show (D.decodeString (D.list D.int) "[1,\"a\"]") ints )
            ]

        _ =
            List.map (\( l, v ) -> Debug.log l v) entries
    in
    Platform.worker
        { init = \_ -> ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
