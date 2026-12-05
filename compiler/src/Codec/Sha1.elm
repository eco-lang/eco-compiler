module Codec.Sha1 exposing (hex, hexString)

{-| Computes SHA-1 digests (FIPS 180-4), which the package manager uses to check a
downloaded package archive against the hash the registry gives for it, and which
`Compiler.StableIdentity` uses for content-addressed symbol digests.

Every 32-bit word is kept in `[0, 2^32)` via `mask32` (`Bitwise.shiftRightZfBy 0`
after `Bitwise.and 0xFFFFFFFF`), so JavaScript (32-bit signed bitwise) and eco's
native backend (64-bit signed bitwise) produce identical results without `modBy`,
`//`, or `^`. The 16-word message schedule slides in unboxed `Int` parameters so
each 64-byte block runs with zero heap allocations.

@docs hex, hexString

-}

import Bitwise
import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as Decode exposing (Decoder, Step(..))
import Bytes.Encode as Encode


{-| The SHA-1 digest of the bytes, as 40 lowercase hexadecimal digits.

    hex (Bytes.Encode.encode (Bytes.Encode.string "abc"))
        == "a9993e364706816aba3e25717850c26c9cd0d89d"

-}
hex : Bytes -> String
hex message =
    hexPadded (padBytes message)


{-| The SHA-1 digest of a UTF-8 encoded string, as 40 lowercase hexadecimal digits.
Encodes and pads the string in one buffer without an intermediate `Bytes` copy.
-}
hexString : String -> String
hexString text =
    hexPadded (padString text)


hexPadded : Bytes -> String
hexPadded padded =
    let
        blocks =
            Bytes.width padded // 64

        digest =
            Decode.decode
                (Decode.loop ( blocks, State 0x67452301 0xEFCDAB89 0x98BADCFE 0x10325476 0xC3D2E1F0 ) blockStep)
                padded
                |> Maybe.withDefault (State 0 0 0 0 0)
    in
    wordToHex digest.a
        ++ wordToHex digest.b
        ++ wordToHex digest.c
        ++ wordToHex digest.d
        ++ wordToHex digest.e



-- ====== STATE ======


{-| The five words of the hash state.
-}
type alias State =
    { a : Int
    , b : Int
    , c : Int
    , d : Int
    , e : Int
    }


type Words4
    = Words4 Int Int Int Int


{-| Reads the remaining `n` 64-byte blocks and folds each into the hash state.
-}
blockStep : ( Int, State ) -> Decoder (Step ( Int, State ) State)
blockStep ( n, state ) =
    if n <= 0 then
        Decode.succeed (Done state)

    else
        Decode.map4 Words4
            (Decode.unsignedInt32 BE)
            (Decode.unsignedInt32 BE)
            (Decode.unsignedInt32 BE)
            (Decode.unsignedInt32 BE)
            |> Decode.andThen
                (\(Words4 w0 w1 w2 w3) ->
                    Decode.map4 Words4
                        (Decode.unsignedInt32 BE)
                        (Decode.unsignedInt32 BE)
                        (Decode.unsignedInt32 BE)
                        (Decode.unsignedInt32 BE)
                        |> Decode.andThen
                            (\(Words4 w4 w5 w6 w7) ->
                                Decode.map4 Words4
                                    (Decode.unsignedInt32 BE)
                                    (Decode.unsignedInt32 BE)
                                    (Decode.unsignedInt32 BE)
                                    (Decode.unsignedInt32 BE)
                                    |> Decode.andThen
                                        (\(Words4 w8 w9 w10 w11) ->
                                            Decode.map4
                                                (\w12 w13 w14 w15 ->
                                                    Loop
                                                        ( n - 1
                                                        , processBlock state w0 w1 w2 w3 w4 w5 w6 w7 w8 w9 w10 w11 w12 w13 w14 w15
                                                        )
                                                )
                                                (Decode.unsignedInt32 BE)
                                                (Decode.unsignedInt32 BE)
                                                (Decode.unsignedInt32 BE)
                                                (Decode.unsignedInt32 BE)
                                        )
                            )
                )



-- ====== PADDING ======


{-| The message followed by a 1 bit, zero bits up to 56 bytes past a multiple of 64,
and the message's length in bits as a big-endian 64-bit number.
-}
padBytes : Bytes -> Bytes
padBytes message =
    padEncoder (Bytes.width message) (Encode.bytes message)


padString : String -> Bytes
padString text =
    padEncoder (Encode.getStringWidth text) (Encode.string text)


padEncoder : Int -> Encode.Encoder -> Bytes
padEncoder len body =
    let
        zeros =
            modBy 64 (55 - len)

        bitLength =
            len * 8

        tail =
            [ Encode.unsignedInt32 BE (bitLength // 4294967296)
            , Encode.unsignedInt32 BE (modBy 4294967296 bitLength)
            ]
    in
    Encode.encode
        (Encode.sequence
            (body :: Encode.unsignedInt8 0x80 :: zeroEncoders zeros tail)
        )


zeroEncoders : Int -> List Encode.Encoder -> List Encode.Encoder
zeroEncoders n tail =
    if n >= 4 then
        Encode.unsignedInt32 BE 0 :: zeroEncoders (n - 4) tail

    else if n == 3 then
        Encode.unsignedInt16 BE 0 :: Encode.unsignedInt8 0 :: tail

    else if n == 2 then
        Encode.unsignedInt16 BE 0 :: tail

    else if n == 1 then
        Encode.unsignedInt8 0 :: tail

    else
        tail



-- ====== COMPRESSION ======


{-| Folds one 16-word block into the state with zero heap allocations.
-}
processBlock :
    State
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> State
processBlock state w0 w1 w2 w3 w4 w5 w6 w7 w8 w9 w10 w11 w12 w13 w14 w15 =
    rounds0To15 state 0 state.a state.b state.c state.d state.e w0 w1 w2 w3 w4 w5 w6 w7 w8 w9 w10 w11 w12 w13 w14 w15


rounds0To15 :
    State
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> State
rounds0To15 orig t a b c d e w0 w1 w2 w3 w4 w5 w6 w7 w8 w9 w10 w11 w12 w13 w14 w15 =
    if t >= 16 then
        rounds16To79 orig 16 a b c d e w0 w1 w2 w3 w4 w5 w6 w7 w8 w9 w10 w11 w12 w13 w14 w15

    else
        let
            f =
                or32 (and32 b c) (and32 (not32 b) d)

            temp =
                mask32 (rotl5 a + f + e + 0x5A827999 + w0)
        in
        rounds0To15 orig (t + 1) temp a (rotl30 b) c d w1 w2 w3 w4 w5 w6 w7 w8 w9 w10 w11 w12 w13 w14 w15 w0


rounds16To79 :
    State
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> Int
    -> State
rounds16To79 orig t a b c d e w0 w1 w2 w3 w4 w5 w6 w7 w8 w9 w10 w11 w12 w13 w14 w15 =
    if t >= 80 then
        { a = mask32 (orig.a + a)
        , b = mask32 (orig.b + b)
        , c = mask32 (orig.c + c)
        , d = mask32 (orig.d + d)
        , e = mask32 (orig.e + e)
        }

    else
        let
            wNew =
                rotl1 (xor32 (xor32 w13 w8) (xor32 w2 w0))

            temp =
                if t < 20 then
                    mask32 (rotl5 a + or32 (and32 b c) (and32 (not32 b) d) + e + 0x5A827999 + wNew)

                else if t < 40 then
                    mask32 (rotl5 a + xor32 (xor32 b c) d + e + 0x6ED9EBA1 + wNew)

                else if t < 60 then
                    mask32 (rotl5 a + or32 (or32 (and32 b c) (and32 b d)) (and32 c d) + e + 0x8F1BBCDC + wNew)

                else
                    mask32 (rotl5 a + xor32 (xor32 b c) d + e + 0xCA62C1D6 + wNew)
        in
        rounds16To79 orig (t + 1) temp a (rotl30 b) c d w1 w2 w3 w4 w5 w6 w7 w8 w9 w10 w11 w12 w13 w14 w15 wNew



-- ====== WORD ARITHMETIC ======


{-| Truncates an integer to an unsigned 32-bit word in `[0, 2^32)` identically on
JavaScript and eco's 64-bit native backend.
-}
mask32 : Int -> Int
mask32 x =
    Bitwise.shiftRightZfBy 0 (Bitwise.and 0xFFFFFFFF x)


rotl1 : Int -> Int
rotl1 x =
    mask32 (Bitwise.or (Bitwise.shiftLeftBy 1 x) (Bitwise.shiftRightZfBy 31 x))


rotl5 : Int -> Int
rotl5 x =
    mask32 (Bitwise.or (Bitwise.shiftLeftBy 5 x) (Bitwise.shiftRightZfBy 27 x))


rotl30 : Int -> Int
rotl30 x =
    mask32 (Bitwise.or (Bitwise.shiftLeftBy 30 x) (Bitwise.shiftRightZfBy 2 x))


and32 : Int -> Int -> Int
and32 x y =
    Bitwise.shiftRightZfBy 0 (Bitwise.and x y)


or32 : Int -> Int -> Int
or32 x y =
    Bitwise.shiftRightZfBy 0 (Bitwise.or x y)


xor32 : Int -> Int -> Int
xor32 x y =
    Bitwise.shiftRightZfBy 0 (Bitwise.xor x y)


not32 : Int -> Int
not32 x =
    Bitwise.shiftRightZfBy 0 (Bitwise.xor 0xFFFFFFFF x)



-- ====== HEX ======


{-| The word as 8 lowercase hexadecimal digits.
-}
wordToHex : Int -> String
wordToHex w =
    String.fromList
        [ hexDigit (Bitwise.and 0x0F (Bitwise.shiftRightZfBy 28 w))
        , hexDigit (Bitwise.and 0x0F (Bitwise.shiftRightZfBy 24 w))
        , hexDigit (Bitwise.and 0x0F (Bitwise.shiftRightZfBy 20 w))
        , hexDigit (Bitwise.and 0x0F (Bitwise.shiftRightZfBy 16 w))
        , hexDigit (Bitwise.and 0x0F (Bitwise.shiftRightZfBy 12 w))
        , hexDigit (Bitwise.and 0x0F (Bitwise.shiftRightZfBy 8 w))
        , hexDigit (Bitwise.and 0x0F (Bitwise.shiftRightZfBy 4 w))
        , hexDigit (Bitwise.and 0x0F w)
        ]


hexDigit : Int -> Char
hexDigit n =
    if n < 10 then
        Char.fromCode (48 + n)

    else
        Char.fromCode (87 + n)
