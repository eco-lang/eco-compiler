module Utils.Bytes.DirectTest exposing (suite)

{-| Tests of the decoders of `Utils.Bytes.Direct`, which read in the direct style of `Fast` what the decoders of the
same names in `Utils.Bytes.Decode` read, and of the bytes that `Utils.Bytes.Encode.uintV` writes. The state file of the
monomorphizer is read with the first and written with the second, and a file that one build writes must be the file
that any other build of the same program writes, so neither may read or write a number in another way than before.

What the tests establish:

  - "uintV: the bytes": for numbers at every width of the varint, `Utils.Bytes.Encode.uintV` writes seven bits a byte,
    lowest first, with the top bit set on every byte but the last. The expected bytes are made here, a byte at a time.
  - "uintV: both decoders": for the same numbers, both decoders read the number back.
  - "sintV: both decoders": the same for numbers of either sign.
  - "cut and damaged bytes": for every proper prefix of those encodings, and for byte strings of up to seven bytes made
    by a fixed pseudo-random sequence, `Utils.Bytes.Direct.uintV` and `sintV` give what the decoders of
    `Utils.Bytes.Decode` give: the same number, or both fail. Among them are numbers of more than five bytes, which
    both refuse.
  - "float": both decoders read back a float written most significant byte first, and both fail on seven bytes.

Among what is not tested: numbers of 2^31 and more, which `uintV` is not for.

-}

import Bytes exposing (Bytes)
import Bytes.Decode
import Bytes.Encode
import Expect
import Fast
import Test exposing (Test, describe, test)
import Utils.Bytes.Decode as Kernel
import Utils.Bytes.Direct as Direct
import Utils.Bytes.Encode as UE


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Utils.Bytes.Direct"
        [ test "uintV: the bytes" <|
            \_ ->
                List.filter (\n -> bytesOf (Bytes.Encode.encode (UE.uintV n)) /= sevenBits n) numbers
                    |> Expect.equal []
        , test "uintV: both decoders" <|
            \_ ->
                List.filter
                    (\n ->
                        let
                            encoded : Bytes
                            encoded =
                                Bytes.Encode.encode (UE.uintV n)
                        in
                        Bytes.Decode.decode Kernel.uintV encoded /= Just n || Fast.decode Direct.uintV encoded /= Just n
                    )
                    numbers
                    |> Expect.equal []
        , test "sintV: both decoders" <|
            \_ ->
                List.filter
                    (\n ->
                        let
                            encoded : Bytes
                            encoded =
                                Bytes.Encode.encode (UE.sintV n)
                        in
                        Bytes.Decode.decode Kernel.sintV encoded /= Just n || Fast.decode Direct.sintV encoded /= Just n
                    )
                    (List.concatMap (\n -> [ n // 4, -(n // 4), -(n // 4) - 1 ]) numbers)
                    |> Expect.equal []
        , test "cut and damaged bytes" <|
            \_ ->
                let
                    inputs : List (List Int)
                    inputs =
                        List.concatMap (\n -> prefixes (sevenBits n)) numbers ++ pseudoRandom 3000 1 []

                    differs : List Int -> Bool
                    differs input =
                        let
                            bytes : Bytes
                            bytes =
                                fromInts input
                        in
                        (Bytes.Decode.decode Kernel.uintV bytes /= Fast.decode Direct.uintV bytes)
                            || (Bytes.Decode.decode Kernel.sintV bytes /= Fast.decode Direct.sintV bytes)
                in
                ( List.filter differs inputs
                , List.length (List.filter (\input -> Fast.decode Direct.uintV (fromInts input) == Nothing) inputs) > 100
                , List.length (List.filter (\input -> Fast.decode Direct.uintV (fromInts input) /= Nothing) inputs) > 100
                )
                    |> Expect.equal ( [], True, True )
        , test "float" <|
            \_ ->
                let
                    encoded : Bytes
                    encoded =
                        Bytes.Encode.encode (UE.float 1.5)

                    short : Bytes
                    short =
                        fromInts (List.take 7 (bytesOf encoded))
                in
                ( ( Bytes.Decode.decode Kernel.float encoded, Fast.decode Direct.float encoded )
                , ( Bytes.Decode.decode Kernel.float short, Fast.decode Direct.float short )
                )
                    |> Expect.equal ( ( Just 1.5, Just 1.5 ), ( Nothing, Nothing ) )
        ]


{-| Numbers at both ends of every width of the varint, below 2^31.
-}
numbers : List Int
numbers =
    [ 0, 1, 2, 126, 127, 128, 129, 255, 256, 16382, 16383, 16384, 16385, 65535, 65536, 2097151, 2097152, 2097153, 16777215, 16777216, 268435454, 268435455, 268435456, 268435457, 1073741823, 1073741824, 2147483646, 2147483647 ]


{-| The varint of a number that is not negative, a byte at a time.
-}
sevenBits : Int -> List Int
sevenBits n =
    if n < 128 then
        [ n ]

    else
        (128 + modBy 128 n) :: sevenBits (n // 128)


{-| The proper prefixes of a list, and the list itself.
-}
prefixes : List a -> List (List a)
prefixes xs =
    List.map (\n -> List.take n xs) (List.range 0 (List.length xs))


{-| Byte strings of up to seven bytes from a fixed sequence. Half of the bytes have the top bit set, so that numbers
of every width, and of too many bytes, are among them.
-}
pseudoRandom : Int -> Int -> List (List Int) -> List (List Int)
pseudoRandom count seed acc =
    if count <= 0 then
        acc

    else
        let
            ( input, seed1 ) =
                pseudoBytes (modBy 8 (seed // 7)) (step seed) []
        in
        pseudoRandom (count - 1) seed1 (input :: acc)


pseudoBytes : Int -> Int -> List Int -> ( List Int, Int )
pseudoBytes left seed acc =
    if left <= 0 then
        ( acc, seed )

    else
        pseudoBytes (left - 1) (step seed) (modBy 256 (seed // 16) :: acc)


{-| The next number of the sequence, below 2^31.
-}
step : Int -> Int
step seed =
    modBy 2147483648 (seed * 48271 + 12345)


fromInts : List Int -> Bytes
fromInts ints =
    Bytes.Encode.encode (Bytes.Encode.sequence (List.map Bytes.Encode.unsignedInt8 ints))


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
