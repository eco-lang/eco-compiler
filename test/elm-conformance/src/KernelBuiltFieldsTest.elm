module KernelBuiltFieldsTest exposing (main)

{-| Maybe, tuple and Result values that kernels build and compiled code takes apart.

Compiled code reads a field where and how its static type says, raw for Int, Float and Char, and
does not check. A kernel that stored a boxed Int in such a field would therefore give a wrong
number, not an error. The values here come from concrete kernels such as `String.toInt` and
polymorphic ones such as `Bytes.Decode.decode` and `Json.Decode.decodeString`, along with some that
elm/core builds, and go through functions such as `List.filterMap` and `List.unzip`.

The Bytes decoders are chosen at run time, so that the kernel decodes and not the fused read that
eco compiles for a decoder it can see.

The expected values are recorded from Elm on node.

-}

-- CHECK: toInt: 4
-- CHECK: toFloat: 4.5
-- CHECK: uncons: 196
-- CHECK: bytes-u8: -38
-- CHECK: bytes-f32: 7.479430553333711e-41
-- CHECK: bytes-pair: 3
-- CHECK: json-int: 41
-- CHECK: json-float: 4.5
-- CHECK: json-maybe: 11
-- CHECK: json-kv: 4
-- CHECK: json-pairs: (3,2)
-- CHECK: regex: 14
-- CHECK: dict-get: 30
-- CHECK: dict-unzip: 33
-- CHECK: array-get: 4
-- CHECK: head: 11
-- CHECK: maximum: 2.5
-- CHECK: m: Nothing
-- CHECK: m: Just 8
-- CHECK: debuglog-maybe: 8
-- CHECK: p: 1
-- CHECK: q: 2
-- CHECK: map2-debuglog: 3
-- CHECK: map2-pair-unzip: (3,"ab")

import Array
import Bytes exposing (Endianness(..))
import Bytes.Decode as BD
import Bytes.Encode as BE
import Dict
import Json.Decode as JD
import Json.Encode as JE
import Regex


{-| Returns `x` when `n` is even and `y` when it is odd, a choice made at run time.
-}
pick : Int -> a -> a -> a
pick n x y =
    if modBy 2 n == 0 then x else y


{-| Three buffers of one byte each. The last is negative when read as signed.
-}
u8s : List Bytes.Bytes
u8s =
    List.map (\n -> BE.encode (BE.unsignedInt8 n)) [ 7, 11, 200 ]


{-| Two buffers holding a little-endian 32-bit float each.
-}
f32s : List Bytes.Bytes
f32s =
    List.map (\f -> BE.encode (BE.float32 LE f)) [ 1.5, 2.25 ]


{-| Logs `v` under `label`.
-}
log : String -> a -> ()
log label v =
    let
        _ =
            Debug.log label v
    in
    ()


main : Program () () ()
main =
    let
        n =
            List.length u8s

        u8dec =
            pick n BD.unsignedInt8 BD.signedInt8

        f32dec =
            pick n (BD.float32 LE) (BD.float32 BE)

        pairDec =
            BD.map2 Tuple.pair BD.unsignedInt8 BD.unsignedInt8

        pairs =
            List.filterMap (BD.decode (pick n pairDec pairDec))
                [ BE.encode (BE.sequence [ BE.unsignedInt8 1, BE.unsignedInt8 2 ]), BE.encode (BE.unsignedInt8 3) ]

        jsonInts =
            List.filterMap (JD.decodeString JD.int >> Result.toMaybe) [ "1", "x", "40" ]

        jsonFloats =
            List.filterMap (JD.decodeValue JD.float >> Result.toMaybe) [ JE.float 0.5, JE.string "no", JE.float 4 ]

        jsonMaybe =
            List.filterMap (JD.decodeString (JD.maybe JD.int) >> Result.withDefault Nothing) [ "5", "null", "6" ]

        kv =
            JD.decodeString (JD.keyValuePairs JD.float) """{"a":1.5,"b":2.5}""" |> Result.withDefault [] |> List.unzip |> Tuple.second

        jsonPairs =
            JD.decodeString (JD.list (JD.map2 Tuple.pair (JD.index 0 JD.int) (JD.index 1 JD.float))) "[[1,0.5],[2,1.5]]"
                |> Result.withDefault []
                |> List.unzip

        chars =
            List.filterMap String.uncons [ "ab", "", "cd" ] |> List.unzip |> Tuple.first

        regexIdx =
            Regex.find (Maybe.withDefault Regex.never (Regex.fromString "o")) "foo boo" |> List.map .index

        dict =
            Dict.fromList [ ( 1, 10 ), ( 2, 20 ) ]

        arrs =
            [ Array.fromList [ 3, 4 ], Array.empty ]
    in
    Platform.worker
        { init =
            \_ ->
                let
                    _ = log "toInt" (List.filterMap String.toInt [ "1", "x", "3" ] |> List.sum)
                    _ = log "toFloat" (List.filterMap String.toFloat [ "1.5", "x", "3" ] |> List.sum)
                    _ = log "uncons" (List.map Char.toCode chars |> List.sum)
                    _ = log "bytes-u8" (List.filterMap (BD.decode u8dec) u8s |> List.sum)
                    _ = log "bytes-f32" (List.filterMap (BD.decode f32dec) f32s |> List.sum)
                    _ = log "bytes-pair" (List.unzip pairs |> (\( a, b ) -> List.sum a + List.sum b))
                    _ = log "json-int" (List.sum jsonInts)
                    _ = log "json-float" (List.sum jsonFloats)
                    _ = log "json-maybe" (List.sum jsonMaybe)
                    _ = log "json-kv" (List.sum kv)
                    _ = log "json-pairs" (jsonPairs |> (\( a, b ) -> ( List.sum a, List.sum b )))
                    _ = log "regex" (List.sum regexIdx)
                    _ = log "dict-get" (List.filterMap (\k -> Dict.get k dict) [ 1, 3, 2 ] |> List.sum)
                    _ = log "dict-unzip" (Dict.toList dict |> List.unzip |> (\( a, b ) -> List.sum a + List.sum b))
                    _ = log "array-get" (List.filterMap (Array.get 1) arrs |> List.sum)
                    _ = log "head" (List.filterMap List.head [ [ 5 ], [], [ 6 ] ] |> List.sum)
                    _ = log "maximum" (List.filterMap List.maximum [ [ 1.5, 2.5 ], [] ] |> List.sum)
                    _ = log "debuglog-maybe" (List.filterMap (Debug.log "m") [ Just 8, Nothing ] |> List.sum)
                    _ = log "map2-debuglog" (List.map2 (Debug.log) [ "p", "q" ] [ 1, 2 ] |> List.sum)
                    _ = log "map2-pair-unzip" (List.map2 Tuple.pair [ 1, 2 ] [ 'a', 'b' ] |> List.unzip |> (\( a, b ) -> ( List.sum a, String.fromList b )))
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
