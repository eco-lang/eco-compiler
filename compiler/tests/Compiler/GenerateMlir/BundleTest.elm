module Compiler.GenerateMlir.BundleTest exposing (suite)

{-| Tests the bundle writer `Compiler.GenerateMlir.Bundle` and the 128-bit hash it
uses, `Eco.Hash.bytes128`. The back end reads a bundle with a parser of its own, so a
mistake in the layout would otherwise show only when a program is lowered.

The fixtures are fragments of a few bytes that are not MLIR. The tests read a bundle
back with a decoder written here from the format in the docstring of
`Compiler.GenerateMlir.Bundle`.

  - "bytes128": the hash has the MurmurHash3 (`x86_128`, seed 0) value, in hexadecimal
    digits, for no bytes, for "a", and for a 33-byte string, which is two
    16-byte blocks and a tail.
  - "encode: header and index": a bundle of two fragments starts with `"ECOB"`, the
    format version and the count 2. Its index entries have, in order, the kind, name,
    bucket, length and hash of the fragments given. Each offset is a multiple of 8, and
    the fragment's bytes are at that offset.
  - "encode: no fragments": the header has the count 0.

Among what is not tested: `encodeFragment`, the total size of a bundle, the bytes
used as padding, and the back end's reader.

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.GenerateMlir.Bundle as Bundle
import Eco.Hash
import Expect
import Test exposing (Test, describe, test)


{-| The tests of the hash and of `Bundle.encode`.
-}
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


{-| Returns the fragment of a unit, given as its kind, name and bucket, that holds
the given byte values, with their hash.
-}
fragment : ( Int, String, Int ) -> List Int -> Bundle.Fragment
fragment unit bytes =
    let
        b =
            BE.encode (BE.sequence (List.map BE.unsignedInt8 bytes))
    in
    { unit = unit, bytes = b, hash = Eco.Hash.bytes128 b }


{-| One index entry of a bundle, as `decodeEntry` reads it. `offset` counts bytes from
the start of the bundle, and `hash` is 32 lowercase hexadecimal digits.
-}
type alias Entry =
    { kind : Int, bucket : Int, name : String, offset : Int, length : Int, hash : String }


{-| A decoder for the start of a bundle: its magic string, format version and fragment
count, and then that many index entries. It does not read the fragments.
-}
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


{-| A decoder for one index entry.
-}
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


{-| A decoder for eight bytes, the low byte first, as a number that is not negative. It
is exact for values up to 2^53 when the tests run as JavaScript.
-}
u64 : BD.Decoder Int
u64 =
    BD.map2 (\lo hi -> lo + hi * 4294967296) (BD.unsignedInt32 Bytes.LE) (BD.unsignedInt32 Bytes.LE)


{-| Produces the step of a `BD.loop` that reads as many bytes as the count it starts
with, and gives their hexadecimal digits in the order read.
-}
hexByte : ( Int, List String ) -> BD.Decoder (BD.Step ( Int, List String ) String)
hexByte ( k, acc ) =
    if k == 0 then
        BD.succeed (BD.Done (String.concat (List.reverse acc)))

    else
        BD.map (\b -> BD.Loop ( k - 1, hex2 b :: acc )) BD.unsignedInt8


{-| Returns a byte as two lowercase hexadecimal digits.
-}
hex2 : Int -> String
hex2 b =
    String.fromList [ hexDigit (b // 16), hexDigit (modBy 16 b) ]


{-| Returns the lowercase hexadecimal digit for a number from 0 to 15.
-}
hexDigit : Int -> Char
hexDigit d =
    String.toList "0123456789abcdef" |> List.drop d |> List.head |> Maybe.withDefault '?'


{-| Returns the values of the `length` bytes at `offset`, or `Nothing` when `bytes` ends
before them.
-}
slice : Int -> Int -> Bytes -> Maybe (List Int)
slice offset length bytes =
    BD.decode
        (BD.bytes offset
            |> BD.andThen (\_ -> BD.loop ( length, [] ) (\( k, acc ) -> if k == 0 then BD.succeed (BD.Done (List.reverse acc)) else BD.map (\b -> BD.Loop ( k - 1, b :: acc )) BD.unsignedInt8))
        )
        bytes
