module Codec.Utf8Test exposing (suite)

{-| Checks that `Codec.Utf8.decodeLossy` replaces each maximal invalid subsequence with one U+FFFD,
as the module defines it. A decoder that replaced a different number of bytes at a time would still
give a readable text, so the mistake would be easy to miss.

Each `case_` decodes a list of bytes and compares the code points: valid ASCII and multi-byte text,
a sequence cut short by the end of the input or by a byte that cannot continue it, a stray
continuation byte, an overlong form, a surrogate, a code point above U+10FFFF and a lead byte that
is never valid. The last test checks that `decode` gives back a text that `encode` wrote.

The replacement is meant to be the one Node makes: the expected code points were recorded from
`Buffer.from([...]).toString("utf8")`.

Among what is not tested: `decode` on invalid input, whose result depends on the host.

-}

import Bytes.Encode as Encode
import Codec.Utf8 as Utf8
import Expect
import Test exposing (Test)


{-| Returns the code points of the text `decodeLossy` gives for `bytes`.
-}
codePoints : List Int -> List Int
codePoints bytes =
    Encode.sequence (List.map Encode.unsignedInt8 bytes)
        |> Encode.encode
        |> Utf8.decodeLossy
        |> String.toList
        |> List.map Char.toCode


{-| Makes a test that `bytes` decode lossily to the code points `expected`.
-}
case_ : String -> List Int -> List Int -> Test
case_ name bytes expected =
    Test.test name <| \_ -> codePoints bytes |> Expect.equal expected


{-| The decoding tests, and the round trip through `encode` and `decode`.
-}
suite : Test
suite =
    Test.describe "Codec.Utf8"
        [ case_ "ascii" [ 0x61, 0x62, 0x63 ] [ 97, 98, 99 ]
        , case_ "multi-byte" [ 0xC3, 0xA9, 0xE2, 0x82, 0xAC, 0xF0, 0x9F, 0x98, 0x80 ] [ 233, 8364, 128512 ]
        , case_ "truncated sequence" [ 0x61, 0xE2, 0x82 ] [ 97, 65533 ]
        , case_ "stray continuation" [ 0x80, 0x61 ] [ 65533, 97 ]
        , case_ "overlong form" [ 0xC0, 0xAF, 0x61 ] [ 65533, 65533, 97 ]
        , case_ "surrogate" [ 0xED, 0xA0, 0x80, 0x61 ] [ 65533, 65533, 65533, 97 ]
        , case_ "bad second byte" [ 0xE2, 0x41, 0x42 ] [ 65533, 65, 66 ]
        , case_ "above U+10FFFF" [ 0xF4, 0x90, 0x80, 0x80 ] [ 65533, 65533, 65533, 65533 ]
        , case_ "0xF5 lead" [ 0xF5, 0x61 ] [ 65533, 97 ]
        , Test.test "encode then decode" <|
            \_ -> Utf8.decode (Utf8.encode "héllo €") |> Expect.equal "héllo €"
        ]
