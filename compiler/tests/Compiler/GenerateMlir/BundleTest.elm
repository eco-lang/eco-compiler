module Compiler.GenerateMlir.BundleTest exposing (suite)

{-| Tests the bundle writer `Compiler.GenerateMlir.Bundle` and the 128-bit hash
kernel it uses (plans/incremental-front-end-04-mlir-fragment-cache.md, steps C2
and C3).

What the tests establish:

  - "bytes128": `Eco.Hash.bytes128` is MurmurHash3\_x86\_128 with seed 0, lanes
    h1..h4 as 8 hex digits each: all zeros for no bytes, the reference value
    for "a", and the reference value for a 33-byte input (two blocks and a tail).
  - "encode: header and index": `"ECOB"`, the format version and the unit count;
    each index entry's kind, bucket, name, offset, length and hash; the
    fragments 8-aligned, in order, with their bytes at their offsets.
  - "encode: no fragments": the header alone, padded to 8.

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.GenerateMlir.Bundle as Bundle
import Eco.Hash
import Expect
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "Compiler.GenerateMlir.Bundle"
        [ test "bytes128" <|
            \_ ->
                List.map (BE.encode << BE.string) [ "", "a", "The quick brown fox jumps over th" ]
                    |> List.map Eco.Hash.bytes128
                    |> Expect.equal
                        [ "00000000000000000000000000000000"
                        , "a794933c5556b01b5556b01b5556b01b"
                        , "ad6ec1aed6ad260a9d041c4aebac7c8b"
                        ]
        , test "encode: header and index" <|
            \_ ->
                let
                    f1 =
                        fragment ( 0, "a/b:M", 1 ) [ 1, 2, 3 ]

                    f2 =
                        fragment ( 4, "link", 0 ) [ 9, 8, 7, 6, 5, 4, 3, 2, 1 ]

                    bundle =
                        Bundle.encode [ f1, f2 ]
                in
                case BD.decode decodeBundle bundle of
                    Just ( header, entries ) ->
                        Expect.all
                            [ \_ -> Expect.equal ( "ECOB", Bundle.formatVersion, 2 ) header
                            , \_ ->
                                List.map (\e -> ( e.kind, e.name, e.bucket )) entries
                                    |> Expect.equal [ ( 0, "a/b:M", 1 ), ( 4, "link", 0 ) ]
                            , \_ -> List.map (\e -> modBy 8 e.offset) entries |> Expect.equal [ 0, 0 ]
                            , \_ -> List.map .length entries |> Expect.equal [ 3, 9 ]
                            , \_ -> List.map .hash entries |> Expect.equal [ f1.hash, f2.hash ]
                            , \_ ->
                                List.map (\e -> slice e.offset e.length bundle) entries
                                    |> Expect.equal [ Just [ 1, 2, 3 ], Just [ 9, 8, 7, 6, 5, 4, 3, 2, 1 ] ]
                            ]
                            ()

                    Nothing ->
                        Expect.fail "the bundle did not decode"
        , test "encode: no fragments" <|
            \_ ->
                Bundle.encode []
                    |> BD.decode decodeBundle
                    |> Maybe.map Tuple.first
                    |> Expect.equal (Just ( "ECOB", Bundle.formatVersion, 0 ))
        ]


fragment : ( Int, String, Int ) -> List Int -> Bundle.Fragment
fragment unit bytes =
    let
        b =
            BE.encode (BE.sequence (List.map BE.unsignedInt8 bytes))
    in
    { unit = unit, bytes = b, hash = Eco.Hash.bytes128 b }


type alias Entry =
    { kind : Int, bucket : Int, name : String, offset : Int, length : Int, hash : String }


decodeBundle : BD.Decoder ( ( String, Int, Int ), List Entry )
decodeBundle =
    BD.map3 (\m v n -> ( m, v, n ))
        (BD.string 4)
        (BD.unsignedInt32 Bytes.LE)
        (BD.unsignedInt32 Bytes.LE)
        |> BD.andThen
            (\(( _, _, n ) as header) ->
                BD.loop ( n, [] )
                    (\( k, acc ) ->
                        if k == 0 then
                            BD.succeed (BD.Done ( header, List.reverse acc ))

                        else
                            BD.map (\e -> BD.Loop ( k - 1, e :: acc )) decodeEntry
                    )
            )


decodeEntry : BD.Decoder Entry
decodeEntry =
    BD.map3 (\kind bucket nameLen -> ( kind, bucket, nameLen ))
        (BD.unsignedInt32 Bytes.LE)
        (BD.unsignedInt32 Bytes.LE)
        (BD.unsignedInt32 Bytes.LE)
        |> BD.andThen
            (\( kind, bucket, nameLen ) ->
                BD.map4 (\name offset length hash -> { kind = kind, bucket = bucket, name = name, offset = offset, length = length, hash = hash })
                    (BD.string nameLen)
                    u64
                    u64
                    (BD.loop ( 16, [] ) hexByte)
            )


u64 : BD.Decoder Int
u64 =
    BD.map2 (\lo hi -> lo + hi * 4294967296) (BD.unsignedInt32 Bytes.LE) (BD.unsignedInt32 Bytes.LE)


hexByte : ( Int, List String ) -> BD.Decoder (BD.Step ( Int, List String ) String)
hexByte ( k, acc ) =
    if k == 0 then
        BD.succeed (BD.Done (String.concat (List.reverse acc)))

    else
        BD.map (\b -> BD.Loop ( k - 1, hex2 b :: acc )) BD.unsignedInt8


hex2 : Int -> String
hex2 b =
    String.fromList [ hexDigit (b // 16), hexDigit (modBy 16 b) ]


hexDigit : Int -> Char
hexDigit d =
    String.toList "0123456789abcdef" |> List.drop d |> List.head |> Maybe.withDefault '?'


slice : Int -> Int -> Bytes -> Maybe (List Int)
slice offset length bytes =
    BD.decode
        (BD.bytes offset
            |> BD.andThen (\_ -> BD.loop ( length, [] ) (\( k, acc ) -> if k == 0 then BD.succeed (BD.Done (List.reverse acc)) else BD.map (\b -> BD.Loop ( k - 1, b :: acc )) BD.unsignedInt8))
        )
        bytes
