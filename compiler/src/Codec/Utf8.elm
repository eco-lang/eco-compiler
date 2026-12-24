module Codec.Utf8 exposing (encode, decode, decodeLossy)

{-| Bytes read as text may not be valid UTF-8, and `Bytes.Decode.string` then
fails or misreads them. This module converts between `String` and UTF-8 `Bytes`,
and decoding always gives a text.

`decodeLossy` puts U+FFFD, the replacement character, in place of each _maximal
invalid subsequence_ and goes on after it. Such a subsequence is either the
start of a character's encoding, as far as it goes before a byte that cannot
continue it or the end of the input, or a single byte that cannot start one.

`decode` tries `Bytes.Decode.string` first and uses `decodeLossy` only when that
fails. The native and JVM kernels fail on all invalid UTF-8. The JavaScript
kernel does not check its input and fails only when it would read past the end of
the bytes, so there most invalid input is misread without a U+FFFD.

@docs encode, decode, decodeLossy

-}

import Bytes exposing (Bytes)
import Bytes.Decode as Decode exposing (Step(..))
import Bytes.Encode as Encode


{-| Returns the UTF-8 encoding of the text.
-}
encode : String -> Bytes
encode text =
    Encode.encode (Encode.string text)


{-| Returns the text that UTF-8 bytes encode.

In native and JVM programs invalid input is decoded as `decodeLossy` does. In
JavaScript that is so only when `Bytes.Decode.string` would read past the end of
the bytes. Other invalid input gives whatever that decoder makes of it.

-}
decode : Bytes -> String
decode bytes =
    case Decode.decode (Decode.string (Bytes.width bytes)) bytes of
        Just text ->
            text

        Nothing ->
            decodeLossy bytes



-- ====== LOSSY DECODING ======


{-| Returns the bytes as numbers from 0 to 255, in order.
-}
toList : Bytes -> List Int
toList bytes =
    let
        step : ( Int, List Int ) -> Decode.Decoder (Step ( Int, List Int ) (List Int))
        step ( n, acc ) =
            if n <= 0 then
                Decode.succeed (Done (List.reverse acc))

            else
                Decode.map (\b -> Loop ( n - 1, b :: acc )) Decode.unsignedInt8
    in
    Decode.decode (Decode.loop ( Bytes.width bytes, [] ) step) bytes
        |> Maybe.withDefault []


{-| Returns the text that UTF-8 bytes encode, with one U+FFFD in place of each
maximal invalid subsequence, on every backend.
-}
decodeLossy : Bytes -> String
decodeLossy bytes =
    decodeHelp (toList bytes) []


{-| Returns the characters decoded so far, `acc`, which holds the most recent
first, followed by the text decoded from `input`.
-}
decodeHelp : List Int -> List Char -> String
decodeHelp input acc =
    case input of
        [] ->
            String.fromList (List.reverse acc)

        b :: rest ->
            if b < 0x80 then
                decodeHelp rest (Char.fromCode b :: acc)

            else
                case sequenceShape b of
                    Just ( count, lo, hi ) ->
                        continue count lo hi (lead b count) rest acc

                    Nothing ->
                        decodeHelp rest (replacement :: acc)


{-| Reads the `count` continuation bytes still missing from a sequence whose code
point so far is `cp`, then decodes the rest of `input` as `decodeHelp` does.

The first of them must be within `lo`..`hi` and the others within 0x80..0xBF. At
a byte that does not fit, or at the end of the input, one U+FFFD stands for the
bytes of the sequence read so far, and decoding resumes at that byte.

-}
continue : Int -> Int -> Int -> Int -> List Int -> List Char -> String
continue count lo hi cp input acc =
    if count == 0 then
        decodeHelp input (Char.fromCode cp :: acc)

    else
        case input of
            b :: rest ->
                if b >= lo && b <= hi then
                    continue (count - 1) 0x80 0xBF (cp * 64 + (b - 0x80)) rest acc

                else
                    decodeHelp input (replacement :: acc)

            [] ->
                decodeHelp [] (replacement :: acc)


{-| Returns, for the first byte of a sequence of two or more, the number of
continuation bytes and the lowest and highest value the first of them may have.
The result is `Nothing` for a byte that cannot start such a sequence.

Together these rule out overlong forms, surrogates and code points above
U+10FFFF.

-}
sequenceShape : Int -> Maybe ( Int, Int, Int )
sequenceShape b =
    if b >= 0xC2 && b <= 0xDF then
        Just ( 1, 0x80, 0xBF )

    else if b == 0xE0 then
        Just ( 2, 0xA0, 0xBF )

    else if b == 0xED then
        Just ( 2, 0x80, 0x9F )

    else if b >= 0xE1 && b <= 0xEF then
        Just ( 2, 0x80, 0xBF )

    else if b == 0xF0 then
        Just ( 3, 0x90, 0xBF )

    else if b >= 0xF1 && b <= 0xF3 then
        Just ( 3, 0x80, 0xBF )

    else if b == 0xF4 then
        Just ( 3, 0x80, 0x8F )

    else
        Nothing


{-| Returns the code-point bits that the lead byte `b` carries in a sequence with
`count` continuation bytes, where `count` is 1 to 3.
-}
lead : Int -> Int -> Int
lead b count =
    case count of
        1 ->
            b - 0xC0

        2 ->
            b - 0xE0

        _ ->
            b - 0xF0


{-| U+FFFD, the character that stands for bytes that cannot be decoded.
-}
replacement : Char
replacement =
    Char.fromCode 0xFFFD
