module Compiler.Monomorphize.Solver.SpecDecodeTest exposing (suite)

{-| Tests of `Compiler.Monomorphize.Solver.SpecDecode`, which reads in the direct style of `Fast` what
`Compiler.Monomorphize.Solver.SpecCodec` writes. `SpecCodec` has decoders of the same names in the style of
`Bytes.Decode`, which the modules of `Compiler.Facts` read their files with. Both read the same bytes, so a build must
get the same value from either, and must be refused by both when the bytes are damaged. Without these tests a tag that
one of them reads otherwise would show only as a build that takes a wrong node from its state file.

The items are written here as bytes, by hand, from the tag numbers of the encoders. There is at least one for every tag
that a node, an expression, a literal, a local definition, a path, a decision tree, a test, a description of a call and
a callback stamp can have.

What the tests establish:

  - "items: both decoders": each of the items is read by both decoders, as the same value.
  - "items: cut and damaged": for every prefix of each item, and for the item with any one byte replaced by each of
    six other bytes, both decoders give the same: the same value, or both refuse.
  - "lists in blocks": a list of 0, 1, 63, 64, 65, 127, 128, 129 and 300 numbers is written by `SpecCodec.listE` as its
    length and its elements, the same bytes as without blocks, and is read back by `listD tok`, by `toks` and by the
    decoder of `SpecCodec`.
  - "rows": rows with short and long lists are read back by both decoders, and no proper prefix of their bytes is.
  - "strings and hashes": `stringD` and `wideD` read back what `stringE` and `wideE` write, as the decoders of
    `SpecCodec` do, and no proper prefix is read.
  - "a count that the bytes do not have": a list, a string and a list of rows whose count is 2^28, with three bytes
    after it, are refused.

Among what is not tested: items written by the encoder from a program, which the tests of the state file
(`SpecStateTest`, `test/scripts/check-state-file.py`) read back.

-}

import Array
import Bytes exposing (Bytes)
import Bytes.Decode
import Bytes.Encode as BE
import Compiler.IR.Mono as Mono
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row(..))
import Compiler.Monomorphize.Solver.SpecDecode as Decode
import Dict
import Expect
import Fast
import Test exposing (Test, describe, test)
import Utils.Bytes.Encode as UE


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.Monomorphize.Solver.SpecDecode"
        [ test "items: both decoders" <|
            \_ ->
                List.filter
                    (\( _, item ) ->
                        let
                            direct : Maybe Codec.Decoded
                            direct =
                                Decode.decodeItem env (fromInts item)
                        in
                        direct == Nothing || Debug.toString direct /= Debug.toString (Codec.decodeItem env (fromInts item))
                    )
                    items
                    |> List.map Tuple.first
                    |> Expect.equal []
        , test "items: cut and damaged" <|
            \_ ->
                let
                    variants : List Int -> List (List Int)
                    variants item =
                        prefixes item
                            ++ List.concatMap
                                (\at -> List.map (\byte -> List.take at item ++ byte :: List.drop (at + 1) item) [ 0, 3, 20, 127, 128, 255 ])
                                (List.range 0 (List.length item - 1))

                    -- As text, since a damaged float can be one that is not equal to itself.
                    differs : List Int -> Bool
                    differs bytes =
                        Debug.toString (Decode.decodeItem env (fromInts bytes)) /= Debug.toString (Codec.decodeItem env (fromInts bytes))

                    all : List (List Int)
                    all =
                        List.concatMap (\( _, item ) -> variants item) items
                in
                ( List.filter (\( _, item ) -> List.any differs (variants item)) items |> List.map Tuple.first
                , List.length (List.filter (\bytes -> Decode.decodeItem env (fromInts bytes) == Nothing) all) > 1000
                )
                    |> Expect.equal ( [], True )
        , test "lists in blocks" <|
            \_ ->
                List.filter
                    (\n ->
                        let
                            numbers : List Int
                            numbers =
                                List.map (\i -> i * 37) (List.range 1 n)

                            written : Bytes
                            written =
                                BE.encode (Codec.listE UE.uintV numbers)
                        in
                        (bytesOf written /= bytesOf (BE.encode (BE.sequence (UE.uintV n :: List.map UE.uintV numbers))))
                            || (Fast.decode (Decode.listD Decode.tok) written /= Just numbers)
                            || (Fast.decode Decode.toks written /= Just numbers)
                            || (Bytes.Decode.decode (Codec.listD Codec.tok) written /= Just numbers)
                    )
                    [ 0, 1, 63, 64, 65, 127, 128, 129, 300 ]
                    |> Expect.equal []
        , test "rows" <|
            \_ ->
                let
                    rows : List Row
                    rows =
                        [ Row 0 [] [] []
                        , Row 3 [ 1, 2, 3 ] [ 200 ] [ 0, 70000 ]
                        , Row 26 (List.range 0 40) (List.range 100 132) (List.range 1000 1032)
                        ]

                    written : Bytes
                    written =
                        BE.encode (Codec.listE Codec.rowEncoder rows)
                in
                ( Fast.decode (Decode.listD Decode.rowDecoder) written == Just rows
                , Bytes.Decode.decode (Codec.listD Codec.rowDecoder) written == Just rows
                , List.filter (\cut -> Fast.decode (Decode.listD Decode.rowDecoder) (fromInts cut) /= Nothing) (properPrefixes (bytesOf written))
                    |> List.length
                )
                    |> Expect.equal ( True, True, 0 )
        , test "strings and hashes" <|
            \_ ->
                let
                    written : Bytes
                    written =
                        BE.encode (BE.sequence [ Codec.stringE "", Codec.stringE "a module", Codec.wideE ( 4503599627370495, 7 ) ])

                    direct : Fast.Decoder ( String, String, ( Int, Int ) )
                    direct =
                        Fast.map3 (\a b c -> ( a, b, c )) Decode.stringD Decode.stringD Decode.wideD

                    kernel : Bytes.Decode.Decoder ( String, String, ( Int, Int ) )
                    kernel =
                        Bytes.Decode.map3 (\a b c -> ( a, b, c )) Codec.stringD Codec.stringD Codec.wideD
                in
                ( Fast.decode direct written
                , Bytes.Decode.decode kernel written
                , List.filter (\cut -> Fast.decode direct (fromInts cut) /= Nothing) (properPrefixes (bytesOf written)) |> List.length
                )
                    |> Expect.equal ( Just ( "", "a module", ( 4503599627370495, 7 ) ), Just ( "", "a module", ( 4503599627370495, 7 ) ), 0 )
        , test "a count that the bytes do not have" <|
            \_ ->
                let
                    damaged : Bytes
                    damaged =
                        BE.encode (BE.sequence [ UE.uintV 268435456, UE.uintV 1, UE.uintV 2, UE.uintV 3 ])
                in
                ( ( Fast.decode (Decode.listD Decode.tok) damaged, Fast.decode Decode.toks damaged )
                , Fast.decode Decode.stringD damaged
                , Fast.decode (Decode.listD Decode.rowDecoder) damaged
                )
                    |> Expect.equal ( ( Nothing, Nothing ), Nothing, Nothing )
        ]



-- ====== ITEMS ======


{-| What the numbers of the items below mean: the rows 0 and 1 are types, the row 2 is a member and the row 3 is
nothing; there are four strings, the last one the digits of a number, and two specs.
-}
env : Codec.Env
env =
    { vals = Array.fromList [ Codec.VType Mono.MInt, Codec.VType Mono.MString, Codec.VMember 7, Codec.VBad ]
    , strings = Array.fromList [ "a", "b", "c", "12345678901" ]
    , specs = Array.fromList [ 100, 101 ]
    , uidOf = \k -> 500 + k
    , rawOf = Dict.fromList [ ( "a", 9 ) ]
    }


{-| Items as bytes, each with a name for the report of a failure.
-}
items : List ( String, List Int )
items =
    List.map (\( name, expr ) -> ( name, define expr )) exprs
        ++ List.map (\( name, node ) -> ( name, node ++ [ 1 ] ++ writes )) nodes


{-| The item of a definition with this expression, of the type 0. Its spec has the type 1 and it wrote nothing.
-}
define : List Int -> List Int
define expr =
    1 :: expr ++ [ 0, 1, 0 ]


{-| Two writes: a tied member and a port.
-}
writes : List Int
writes =
    [ 2, 1, 2, 2, 0, 1, 1, 0 ]


nodes : List ( String, List Int )
nodes =
    [ ( "tail function", [ 2, 1, 0, 0, 17, 0 ] )
    , ( "constructor", [ 3, 0, 1, 2, 0, 0, 6, 1, 0, 0 ] )
    , ( "enum", [ 4, 0, 1, 2, 0, 0, 6, 0 ] )
    , ( "extern", [ 5, 0 ] )
    , ( "manager", [ 6, 0, 1, 2, 0 ] )
    , ( "incoming port", [ 7, 17, 0 ] )
    , ( "outgoing port", [ 8, 17, 0 ] )
    ]


exprs : List ( String, List Int )
exprs =
    [ ( "unit", [ 17 ] )
    , ( "bool", [ 1, 1, 1, 0 ] )
    , ( "int", [ 1, 2, 0, 10, 0 ] )
    , ( "negative int", [ 1, 2, 0, 5, 0 ] )
    , ( "int as digits", [ 1, 2, 1, 3, 0 ] )
    , ( "float", [ 1, 3, 63, 248, 0, 0, 0, 0, 0, 0, 0 ] )
    , ( "char", [ 1, 4, 0, 0 ] )
    , ( "string", [ 1, 5, 1, 0 ] )
    , ( "local", [ 2, 0, 0 ] )
    , ( "global", [ 3, 1, 0 ] )
    , ( "kernel", [ 4, 0, 1, 2, 0 ] )
    , ( "list", [ 5, 2, 17, 17, 0 ] )
    , ( "long list", [ 5, 40 ] ++ List.repeat 40 17 ++ [ 0 ] )
    , ( "closure", [ 6 ] ++ closure ++ [ 17, 0 ] )
    , ( "closure with nothing", [ 6, 1, 0, 1, 2, 0, 0, 0, 0, 0, 0, 17, 0 ] )
    , ( "call", [ 7, 17, 1, 17, 0 ] )
    , ( "tail call", [ 8, 0, 1, 1, 17, 0 ] )
    , ( "if", [ 9, 1, 17, 17, 17, 0 ] )
    , ( "let", [ 10, 1, 0, 17, 17, 0 ] )
    , ( "let of a tail function", [ 10, 2, 0, 1, 0, 0, 17, 17, 0 ] )
    , ( "destruct: root", [ 11, 0, 4, 0, 0, 0, 17, 0 ] )
    , ( "destruct: index", [ 11, 0, 1, 0, 2, 1, 0, 4, 0, 0, 0, 17, 0 ] )
    , ( "destruct: field", [ 11, 0, 2, 0, 0, 4, 0, 0, 0, 17, 0 ] )
    , ( "destruct: unbox and custom", [ 11, 0, 3, 0, 1, 0, 0, 4, 1, 0, 4, 0, 0, 0, 17, 0 ] )
    , ( "destruct: tuples", [ 11, 0, 1, 0, 0, 2, 0, 1, 0, 0, 3, 0, 4, 0, 0, 0, 17, 0 ] )
    , ( "case: inline", [ 12, 0, 1, 1, 17, 1, 0, 2, 17, 0 ] )
    , ( "case: jump", [ 12, 0, 1, 2, 0, 0, 0, 0 ] )
    , ( "case: chain", [ 12, 0, 1 ] ++ chain ++ [ 0, 0 ] )
    , ( "case: fan-out", [ 12, 0, 1 ] ++ fanOut ++ [ 0, 0 ] )
    , ( "record", [ 13, 1, 0, 17, 0 ] )
    , ( "access", [ 14, 17, 0, 0 ] )
    , ( "update", [ 15, 17, 1, 0, 17, 0 ] )
    , ( "pair", [ 16, 2, 17, 17, 0 ] )
    , ( "triple", [ 16, 3, 17, 17, 17, 0 ] )
    , ( "accessor", [ 18, 0, 0 ] )
    , ( "call: curried, known, lambda stamp", [ 19, 17, 1, 17, 0, 2, 1, 0, 4, 1, 0, 2, 0, 0, 0, 1, 1, 0, 1, 2, 1, 0, 1, 0, 2, 1, 0, 1, 1, 0, 1, 1, 0, 0, 1, 2, 1, 1, 1, 0 ] )
    , ( "call: flat, kind and abi, spec stamp", [ 19, 17, 1, 17, 0, 1, 0, 0, 0, 0, 1, 0, 2, 1, 0, 4, 1, 0, 0, 0, 0, 0, 0, 2, 1, 0, 1, 0, 4, 1, 2, 0 ] )
    , ( "call: generic, pap stamp", [ 19, 17, 1, 17, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 1, 3, 0, 1, 1 ] )
    , ( "call: unknown segmentation", [ 19, 17, 1, 17, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0 ] )
    ]


{-| The description of a closure with a source lambda, a member, a capture, a parameter, a kind and an ABI.
-}
closure : List Int
closure =
    [ 0, 0, 1, 2, 1, 0, 1, 2, 1, 0, 17, 1, 1, 0, 0, 1, 0, 4, 1, 1, 0, 1, 1, 0 ]


{-| A chain of eight tests, one of each kind and a second constructor test, over paths of each kind.
-}
chain : List Int
chain =
    [ 3, 8 ]
        ++ [ 1, 0, 0, 1, 0, 1, 2, 0, 3, 0, 4, 1 ]
        ++ [ 2, 0, 2, 4, 0, 0, 1, 0, 0, 2 ]
        ++ [ 3, 0, 1, 0, 0, 3 ]
        ++ [ 1, 0, 0, 4, 0, 6 ]
        ++ [ 1, 0, 0, 5, 0 ]
        ++ [ 1, 0, 0, 6, 1 ]
        ++ [ 1, 0, 0, 7, 1 ]
        ++ [ 1, 0, 0, 1, 0, 1, 2, 0, 0, 0, 0, 3 ]
        ++ [ 1, 17, 2, 0, 0 ]


{-| A fan-out with an edge of each kind.
-}
fanOut : List Int
fanOut =
    [ 4, 1, 0, 0, 4 ]
        ++ [ 1, 0, 1, 2, 0, 3, 0, 4, 2, 1, 17 ]
        ++ [ 2, 0, 6, 2, 0, 0 ]
        ++ [ 3, 0, 1, 17 ]
        ++ [ 4, 1, 1, 17 ]
        ++ [ 1, 17 ]



-- ====== BYTES ======


prefixes : List a -> List (List a)
prefixes xs =
    List.map (\n -> List.take n xs) (List.range 0 (List.length xs))


properPrefixes : List a -> List (List a)
properPrefixes xs =
    List.map (\n -> List.take n xs) (List.range 0 (List.length xs - 1))


fromInts : List Int -> Bytes
fromInts ints =
    BE.encode (BE.sequence (List.map BE.unsignedInt8 ints))


bytesOf : Bytes -> List Int
bytesOf bytes =
    let
        go : ( Int, List Int ) -> Bytes.Decode.Decoder (Bytes.Decode.Step ( Int, List Int ) (List Int))
        go ( left, acc ) =
            if left <= 0 then
                Bytes.Decode.succeed (Bytes.Decode.Done (List.reverse acc))

            else
                Bytes.Decode.map (\byte -> Bytes.Decode.Loop ( left - 1, byte :: acc )) Bytes.Decode.unsignedInt8
    in
    Maybe.withDefault [] (Bytes.Decode.decode (Bytes.Decode.loop ( Bytes.width bytes, [] ) go) bytes)
