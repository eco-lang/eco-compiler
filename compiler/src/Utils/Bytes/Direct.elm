module Utils.Bytes.Direct exposing (uintV, sintV, float)

{-| The decoders of `Utils.Bytes.Decode` that the files of the monomorphizer are read with, in the direct style of
`Fast`: a decoder is a plain function from the bytes and an offset to the next offset and the value, and a read that
fails gives the offset `Fast.bad`.

Each decoder here reads what the decoder of the same name in `Utils.Bytes.Decode` reads, and fails where that one
fails. The other decoders of that module, and the files that are read with them, are not in this style.

@docs uintV, sintV, float

-}

import Bytes
import Fast


{-| A decoder for an unsigned LEB128 varint, as `Utils.Bytes.Encode.uintV` writes it: seven bits of the number in each
byte, lowest bits first, and a byte's top bit set when another byte follows. It fails when a fifth byte still has its
top bit set, so it never reads more than five bytes.

It reads the first two bytes with one read. When fewer than two bytes are left that read fails, and the number is read
a byte at a time, so every input gives what it gives a byte at a time.

-}
uintV : Fast.Decoder Int
uintV b off =
    let
        ( o2, w ) =
            Fast.unsignedInt16 Bytes.LE b off
    in
    if o2 >= Fast.bad then
        uintVMore 0 1 0 b off

    else
        let
            low : Int
            low =
                modBy 256 w
        in
        if low < 0x80 then
            ( off + 1, low )

        else if w < 0x8000 then
            ( o2, low - 0x80 + (w // 256) * 128 )

        else
            uintVMore (low - 0x80 + (w // 256 - 0x80) * 128) 16384 2 b o2


{-| Reads the rest of a varint, given `acc`, the value of the bytes already read, `scale`, the weight of the next
byte's low seven bits, and `k`, the number of bytes already read. It fails when the byte it reads is the fifth and
has its top bit set.
-}
uintVMore : Int -> Int -> Int -> Fast.Decoder Int
uintVMore acc scale k b off =
    let
        ( o, x ) =
            Fast.unsignedInt8 b off
    in
    if x < 0x80 then
        ( o, acc + x * scale )

    else if k >= 4 then
        ( Fast.bad, 0 )

    else
        uintVMore (acc + (x - 0x80) * scale) (scale * 128) (k + 1) b o


{-| A decoder for a signed `Int` written by `Utils.Bytes.Encode.sintV`: a zigzag-encoded `uintV` varint.
-}
sintV : Fast.Decoder Int
sintV b off =
    let
        ( o, z ) =
            uintV b off
    in
    ( o
    , if modBy 2 z == 0 then
        z // 2

      else
        -(z + 1) // 2
    )


{-| A decoder for a 64-bit float, most significant byte first.
-}
float : Fast.Decoder Float
float b off =
    Fast.float64 Bytes.BE b off
