module Data.Int64Test exposing (suite)

{-| Tests for `Data.Int64`, which reads integer literals. If it were wrong on one
host, the compiler would read a large literal as a different number there, and
compile a different program, without an error.

The expected values hold on each host the compiler runs on: JavaScript, where an
`Int` is a double, and native and the JVM, where it is 64 bits. So no test uses a
value needing more than 53 significant bits as an `Int`.

  - `fromLiteral` reads decimal and `0x` literal text modulo 2^64 as two's
    complement. Sign-extended masks, all ones (-1), -2^63, a wrap at 2^64 (to 0),
    and 2^53 come out exact, as do three smaller literals, one of them with
    hexadecimal digits in both cases.
  - `toWords` splits -1, -2^63 and 5000000000 into unsigned 32-bit words, and
    `fromWords` gives -2^30 back from its words.
  - `fromLiteralNearest` gives the value itself for two literals that
    `fromLiteral` can hold.
  - `literalToFloat` gives a literal's exact value, with no wrap, rounded to the
    nearest Float with ties to even, in decimal and hexadecimal: around 2^53, 2^63
    and 2^64, at the largest Float, and as Infinity for 10^400.

Among what is not tested: a literal that a JavaScript host cannot hold, for which
`fromLiteral` gives `Nothing` and `fromLiteralNearest` the nearest double.

-}

import Data.Int64 as Int64
import Expect
import Test exposing (Test)


{-| Checks that `fromLiteral` of `text` is `expected`.
-}
lit : String -> Maybe Int -> Test
lit text expected =
    Test.test ("fromLiteral " ++ text) <|
        \_ -> Int64.fromLiteral text |> Expect.equal expected


{-| The tests of the functions the module docstring lists.
-}
suite : Test
suite =
    Test.describe "Data.Int64"
        [ lit "0xFFFFFFFFC0000000" (Just -1073741824)
        , lit "0xFFFFFFFF80000000" (Just -2147483648)
        , lit "0xFFFFFFFF00000000" (Just -4294967296)
        , lit "0xFFFFFFFFFFFFFFFF" (Just -1)
        , lit "0x8000000000000000" (Just (-4611686018427387904 * 2))
        , lit "0x10000000000000000" (Just 0)
        , lit "18446744073709551615" (Just -1)
        , lit "5000000000" (Just 5000000000)
        , lit "0x1F" (Just 31)
        , lit "0xdeadBEEF" (Just 3735928559)
        , lit "9007199254740992" (Just 9007199254740992)
        , Test.test "toWords of -1 is all ones" <|
            \_ -> Int64.toWords -1 |> Expect.equal ( 0xFFFFFFFF, 0xFFFFFFFF )
        , Test.test "toWords of -2^63" <|
            \_ -> Int64.toWords (-4611686018427387904 * 2) |> Expect.equal ( 0x80000000, 0 )
        , Test.test "toWords of 5000000000" <|
            \_ -> Int64.toWords 5000000000 |> Expect.equal ( 1, 705032704 )
        , Test.test "fromWords inverts toWords for -2^30" <|
            \_ -> Int64.fromWords 0xFFFFFFFF 0xC0000000 |> Expect.equal (Just -1073741824)
        , nearest "0xFFFFFFFFFFFFFFFF" -1
        , nearest "5000000000" 5000000000
        , asFloat "0" 0
        , asFloat "42" 42
        , asFloat "9007199254740992" 9007199254740992
        , asFloat "9007199254740993" 9007199254740992
        , asFloat "9007199254740995" 9007199254740996
        , asFloat "9223372036854775807" 9.223372036854775808e18
        , asFloat "9223372036854775808" 9.223372036854775808e18
        , asFloat "9223372036854776832" 9.223372036854775808e18
        , asFloat "9223372036854776833" 9.223372036854777856e18
        , asFloat "18446744073709551615" 1.8446744073709551616e19
        , asFloat "18446744073709551616" 1.8446744073709551616e19
        , asFloat "36893488147419103232" 3.6893488147419103232e19
        , asFloat "0xFFFFFFFFFFFFFFFF" 1.8446744073709551616e19
        , asFloat "0x10000000000000000" 1.8446744073709551616e19
        , asFloat "0x20000000000001" 9007199254740992
        , asFloat "0x20000000000003" 9007199254740996
        , asFloat "0x1F" 31
        , asFloat ("1" ++ String.repeat 400 "0") (1 / 0)
        , asFloat ("17976931348623157" ++ String.repeat 292 "0") 1.7976931348623157e308
        ]


{-| Checks that `fromLiteralNearest` of `text` is `expected`. The literals used are
ones that `fromLiteral` can hold on every host.
-}
nearest : String -> Int -> Test
nearest text expected =
    Test.test ("fromLiteralNearest " ++ text) <|
        \_ -> Int64.fromLiteralNearest text |> Expect.equal expected


{-| Checks that `literalToFloat` of `text` is `expected`, exactly: the literal's
value with no wrap, rounded once to the nearest Float, ties to even. 2^53 + 1 and
2^63 + 1024 are ties and round down to the even neighbour, the tie 2^53 + 3 rounds
up to it, and 2^63 + 1025, just above a tie, rounds up.
-}
asFloat : String -> Float -> Test
asFloat text expected =
    Test.test ("literalToFloat " ++ String.left 40 text) <|
        \_ ->
            -- Compared with == because Expect.equal refuses Floats.
            (Int64.literalToFloat text == expected)
                |> Expect.equal True
                |> Expect.onFail (String.fromFloat (Int64.literalToFloat text) ++ " /= " ++ String.fromFloat expected)
