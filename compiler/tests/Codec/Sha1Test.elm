module Codec.Sha1Test exposing (suite)

{-| Checks `Codec.Sha1.hex` against known digests, since a wrong digest would make a good download
look corrupt.

The messages are the empty one, "abc", a 56-byte text, a million letters "a", and runs of counting
bytes whose lengths sit around the padding boundaries. SHA-1 pads a message with one marker byte
and an 8-byte length to a whole number of 64-byte blocks. So 55 bytes just fit in one block and 56
do not, 119 just fit in two, and 63, 64, 65 and 128 are at or beside a block's end.

"abc", the 56-byte text and the million "a" are the examples of the SHA standard, FIPS 180. The
expected digests come from `sha1sum` and Python's `hashlib`, not from the code under test.

-}

import Bytes exposing (Bytes)
import Bytes.Encode as Encode
import Codec.Sha1 as Sha1
import Expect
import Test exposing (Test)


{-| Returns the UTF-8 bytes of `s`, which are its ASCII codes for the texts used here.
-}
ascii : String -> Bytes
ascii s =
    Encode.encode (Encode.string s)


{-| Returns the bytes 0, 1, 2, … n - 1, for an `n` of at most 256.
-}
counting : Int -> Bytes
counting n =
    Encode.encode (Encode.sequence (List.map Encode.unsignedInt8 (List.range 0 (n - 1))))


{-| The digest tests.
-}
suite : Test
suite =
    Test.describe "Codec.Sha1"
        [ Test.test "empty message" <|
            \_ -> Sha1.hex (ascii "") |> Expect.equal "da39a3ee5e6b4b0d3255bfef95601890afd80709"
        , Test.test "abc" <|
            \_ -> Sha1.hex (ascii "abc") |> Expect.equal "a9993e364706816aba3e25717850c26c9cd0d89d"
        , Test.test "448-bit message" <|
            \_ ->
                Sha1.hex (ascii "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")
                    |> Expect.equal "84983e441c3bd26ebaae4aa1f95129e5e54670f1"
        , Test.test "one million a" <|
            \_ ->
                Sha1.hex (ascii (String.repeat 1000000 "a"))
                    |> Expect.equal "34aa973cd4c4daa4f61eeb2bdbad27316534016f"
        , Test.test "lengths around the padding boundary" <|
            \_ ->
                List.map (\n -> Sha1.hex (counting n)) [ 55, 56, 63, 64, 65, 119, 128 ]
                    |> Expect.equal
                        [ "8ae2d46729cfe68ff927af5eec9c7d1b66d65ac2"
                        , "636e2ec698dac903498e648bd2f3af641d3c88cb"
                        , "6d942da0c4392b123528f2905c713a3ce28364bd"
                        , "c6138d514ffa2135bfce0ed0b8fac65669917ec7"
                        , "69bd728ad6e13cd76ff19751fde427b00e395746"
                        , "41c89d06001bab4ab78736b44efe7ce18ce6ae08"
                        , "e6434bc401f98603d7eda504790c98c67385d535"
                        ]
        ]
