module Codec.Sha1 exposing (hex)

{-| Computes the SHA-1 digest of some bytes, so that a downloaded file can be checked
against a published hash.

SHA-1 pads the message to a whole number of 64-byte blocks and folds the blocks, one after
another, into a state of five words. Folding in one block takes 80 rounds. Each round uses
one word of the _message schedule_: the block's own 16 words, then 64 more, each made from
four of the 16 before it. The round functions pass 16 words of the schedule along as the
parameters `w0` to `w15`, which are called the _window_.

A _word_ here is an `Int` in `[0, 2^32)`. The word functions keep it there whether `Bitwise`
works on 32-bit or on 64-bit integers, so the digest is the same either way. `mask32` cuts a
sum or a rotation to its low 32 bits. The bitwise functions, such as `and32`, end with
`Bitwise.shiftRightZfBy 0`, because on 32-bit integers the result of `Bitwise.and`, `or` or
`xor` can be negative.

@docs hex

-}

import Bitwise
import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as Decode exposing (Decoder, Step(..))
import Bytes.Encode as Encode


{-| Returns the SHA-1 digest of `message`, as 40 lowercase hexadecimal digits.

    hex (Bytes.Encode.encode (Bytes.Encode.string "abc"))
        == "a9993e364706816aba3e25717850c26c9cd0d89d"

-}
hex : Bytes -> String
hex message =
    hexPadded (padBytes message)


{-| Returns the SHA-1 digest, in hexadecimal, of a message already padded by `padBytes`.
-}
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


{-| The hash state: the five words that the blocks are folded into, and that make up the
digest after the last one.
-}
type alias State =
    { a : Int
    , b : Int
    , c : Int
    , d : Int
    , e : Int
    }


{-| Four words of a block, in the order they are read.
-}
type Words4
    = Words4 Int Int Int Int


{-| Reads the next 64-byte block and folds it into the state, or finishes with the state
when `n`, the number of blocks still to read, is 0.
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


{-| Returns the message followed by a 1 bit, zero bits up to 56 bytes past a multiple of 64,
and the message's length in bits as a big-endian 64-bit number.
-}
padBytes : Bytes -> Bytes
padBytes message =
    padEncoder (Bytes.width message) (Encode.bytes message)


{-| Returns the padded message, given its length in bytes and an encoder for it.
-}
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


{-| Returns `tail` with encoders for `n` zero bytes in front of it, written four at a
time as far as possible.
-}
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


{-| Folds one block, given as its 16 words, into `state`.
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


{-| Runs rounds `t` to 15, whose words are the block's own, and then the other 64. `w0` is
the word for round `t`; each round moves it to the end of the window, so after round 15 the
window holds the block in order again. `orig` is the state before the block.
-}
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


{-| Runs rounds `t` to 79. The window `w0` to `w15` holds the schedule words for rounds
`t - 16` to `t - 1`, from which round `t`'s word is made; the state after round 79 is added
to `orig`.
-}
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


{-| Returns the low 32 bits of `x`, as a word.
-}
mask32 : Int -> Int
mask32 x =
    Bitwise.shiftRightZfBy 0 (Bitwise.and 0xFFFFFFFF x)


{-| Returns the word rotated left by 1 bit.
-}
rotl1 : Int -> Int
rotl1 x =
    mask32 (Bitwise.or (Bitwise.shiftLeftBy 1 x) (Bitwise.shiftRightZfBy 31 x))


{-| Returns the word rotated left by 5 bits.
-}
rotl5 : Int -> Int
rotl5 x =
    mask32 (Bitwise.or (Bitwise.shiftLeftBy 5 x) (Bitwise.shiftRightZfBy 27 x))


{-| Returns the word rotated left by 30 bits.
-}
rotl30 : Int -> Int
rotl30 x =
    mask32 (Bitwise.or (Bitwise.shiftLeftBy 30 x) (Bitwise.shiftRightZfBy 2 x))


{-| Returns the bitwise and of two words, as a word.
-}
and32 : Int -> Int -> Int
and32 x y =
    Bitwise.shiftRightZfBy 0 (Bitwise.and x y)


{-| Returns the bitwise or of two words, as a word.
-}
or32 : Int -> Int -> Int
or32 x y =
    Bitwise.shiftRightZfBy 0 (Bitwise.or x y)


{-| Returns the bitwise exclusive or of two words, as a word.
-}
xor32 : Int -> Int -> Int
xor32 x y =
    Bitwise.shiftRightZfBy 0 (Bitwise.xor x y)


{-| Returns the complement of a word's 32 bits, as a word.
-}
not32 : Int -> Int
not32 x =
    Bitwise.shiftRightZfBy 0 (Bitwise.xor 0xFFFFFFFF x)



-- ====== HEX ======


{-| Returns the word as 8 lowercase hexadecimal digits.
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


{-| Returns the lowercase hexadecimal digit for `n`, which must be from 0 to 15.
-}
hexDigit : Int -> Char
hexDigit n =
    if n < 10 then
        Char.fromCode (48 + n)

    else
        Char.fromCode (87 + n)
