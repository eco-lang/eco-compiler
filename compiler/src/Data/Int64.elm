module Data.Int64 exposing (hostIs64, toWords, fromWords, fromLiteral, fromLiteralNearest, literalToFloat)

{-| Exact 64-bit two's-complement arithmetic for Int literals, on both hosts of
the compiler.

Eco's `Int` is a signed 64-bit integer. The compiler itself runs either natively
(its `Int` is that same i64, and `Bitwise` is 64-bit, CGEN\_085) or as
JavaScript (its `Int` is a double: exact only within 2^53, and `Bitwise` works
on 32 bits). A literal's value is defined as its digits taken modulo 2^64 and
read as two's complement, so `0xFFFFFFFFFFFFFFFF` is `-1`.

This module works on the value as two unsigned 32-bit words `( hi, lo )`, which
both hosts hold exactly, and converts to and from an `Int` only where the host
can hold the result exactly.

A literal also has a meaning at type `Float`: its exact value, however large,
rounded once to the nearest Float (`literalToFloat`). That value is not
`toFloat` of the wrapped `Int` when the literal is 2^63 or more
(plans/eco-0.3.0-elm-exp-issue-fixes.md F3).

@docs hostIs64, toWords, fromWords, fromLiteral, fromLiteralNearest, literalToFloat

-}

import Bitwise


{-| Whether the compiler runs with a 64-bit `Int` (native) rather than a double
(JavaScript). Under JavaScript a shift counts modulo 32, so `1 << 32` is `1`;
natively it counts modulo 64 (CGEN\_085). Evaluated at run time: the front end
folds no Bitwise call.
-}
hostIs64 : Bool
hostIs64 =
    Bitwise.shiftLeftBy 32 1 /= 1


two32 : Int
two32 =
    4294967296


{-| Keeps the low 32 bits of `x` as an unsigned number, on either host.
-}
u32 : Int -> Int
u32 x =
    Bitwise.shiftRightZfBy 0 (Bitwise.and x 0xFFFFFFFF)


{-| Returns `value` as its 64-bit two's complement, split into an unsigned high
and low word. Exact for every `Int` the host holds exactly (natively all of
them; under JavaScript every whole double within the i64 range).
-}
toWords : Int -> ( Int, Int )
toWords value =
    if hostIs64 then
        ( u32 (Bitwise.shiftRightBy 32 value), u32 value )

    else
        let
            -- Division by a power of two and floor are exact on a double.
            hiSigned =
                floor (toFloat value / toFloat two32)
        in
        ( u32 hiSigned, value - hiSigned * two32 )


{-| Returns the `Int` whose 64-bit two's complement is the words `( hi, lo )`,
or `Nothing` when the host cannot hold it exactly (under JavaScript, a value
with more than 53 significant bits).
-}
fromWords : Int -> Int -> Maybe Int
fromWords hi lo =
    if hostIs64 then
        Just (Bitwise.or (Bitwise.shiftLeftBy 32 hi) lo)

    else
        let
            hiSigned =
                if hi >= 0x80000000 then
                    hi - two32

                else
                    hi

            value =
                hiSigned * two32 + lo
        in
        if toWords value == ( hi, lo ) then
            Just value

        else
            Nothing


{-| Returns the value of an integer literal's source text, decimal or `0x`
hexadecimal, taken modulo 2^64 as two's complement, or `Nothing` when the host
cannot hold that value exactly. The text is assumed well formed (the parser has
already scanned it).
-}
fromLiteral : String -> Maybe Int
fromLiteral text =
    let
        ( hi, lo ) =
            literalWords text
    in
    fromWords hi lo


{-| Returns the value `fromLiteral` describes, or, when the host cannot hold it
exactly, the `Int` nearest to it that the host holds (under JavaScript, the
double nearest to it). Natively it is always the exact value. The text is
assumed well formed.
-}
fromLiteralNearest : String -> Int
fromLiteralNearest text =
    let
        ( hi, lo ) =
            literalWords text
    in
    case fromWords hi lo of
        Just exact ->
            exact

        Nothing ->
            let
                hiSigned =
                    if hi >= 0x80000000 then
                        hi - two32

                    else
                        hi
            in
            -- The product is exact; the one addition rounds to the nearest double.
            hiSigned * two32 + lo


{-| The literal's digits modulo 2^64, as unsigned 32-bit words `( hi, lo )`.
-}
literalWords : String -> ( Int, Int )
literalWords text =
    if String.startsWith "0x" text then
        String.foldl (\c acc -> mulAdd 16 (hexValue c) acc) ( 0, 0 ) (String.dropLeft 2 text)

    else
        String.foldl (\c acc -> mulAdd 10 (Char.toCode c - 48) acc) ( 0, 0 ) text



-- ====== THE VALUE AT TYPE FLOAT ======


{-| Returns the exact value of an integer literal's source text, decimal or `0x`
hexadecimal, with no wrap, rounded once to the nearest Float (ties to even):
`"9223372036854775808"` is 2^63, `"0xFFFFFFFFFFFFFFFF"` is 2^64 and
`"9007199254740995"` is 2^53 + 4. A value beyond the Float range is
`Infinity`. The text is assumed well formed.

The digits are accumulated exactly into a natural number held in 24-bit limbs
(every intermediate is below 2^29, exact on both hosts), and the rounding is
done on its bits, so the result is the same on both hosts and does not depend
on `String.toFloat`, which does not read hexadecimal.

-}
literalToFloat : String -> Float
literalToFloat text =
    let
        ( base, digits ) =
            if String.startsWith "0x" text then
                ( 16, List.map hexValue (String.toList (String.dropLeft 2 text)) )

            else
                ( 10, List.map (\c -> Char.toCode c - 48) (String.toList text) )
    in
    List.foldl (bigMulAdd base) [] digits
        |> List.foldl (\limb acc -> limbBits limb ++ acc) []
        |> dropLeadingZeros
        |> roundBits


limbBase : Int
limbBase =
    16777216


{-| `limbs * m + d`, for limbs held least significant first, each below 2^24.
-}
bigMulAdd : Int -> Int -> List Int -> List Int
bigMulAdd m d limbs =
    let
        step limb ( carry, acc ) =
            let
                v =
                    limb * m + carry
            in
            ( v // limbBase, modBy limbBase v :: acc )

        ( lastCarry, reversed ) =
            List.foldl step ( d, [] ) limbs
    in
    if lastCarry > 0 then
        List.reverse (lastCarry :: reversed)

    else
        List.reverse reversed


{-| The 24 bits of a limb, most significant first.
-}
limbBits : Int -> List Int
limbBits limb =
    List.map (\i -> Bitwise.and (Bitwise.shiftRightZfBy i limb) 1) (List.range 0 23 |> List.reverse)


dropLeadingZeros : List Int -> List Int
dropLeadingZeros bits =
    case bits of
        0 :: rest ->
            dropLeadingZeros rest

        _ ->
            bits


{-| The Float nearest to the natural number whose bits, most significant first
and starting with a 1 (or empty, for 0), are given: the first 53 bits are the
significand, the next one the rounding bit, and any 1 after it makes the
rounding bit's tie a value above the halfway point.
-}
roundBits : List Int -> Float
roundBits bits =
    let
        width =
            List.length bits

        bitsToFloat =
            List.foldl (\b acc -> acc * 2 + toFloat b) 0
    in
    if width <= 53 then
        bitsToFloat bits

    else
        let
            significand =
                bitsToFloat (List.take 53 bits)

            rest =
                List.drop 53 bits

            roundBit =
                List.head rest == Just 1

            sticky =
                List.any (\b -> b == 1) (List.drop 1 rest)

            lastBitOdd =
                List.drop 52 bits |> List.head |> (==) (Just 1)

            rounded =
                if roundBit && (sticky || lastBitOdd) then
                    significand + 1

                else
                    significand
        in
        -- Both factors are exact, so the product rounds only by overflowing to Infinity.
        rounded * (2 ^ toFloat (width - 53))


{-| `( hi, lo ) * m + d` modulo 2^64, for `m` and `d` below 2^5. Every
intermediate is below 2^37, exact on both hosts.
-}
mulAdd : Int -> Int -> ( Int, Int ) -> ( Int, Int )
mulAdd m d ( hi, lo ) =
    let
        loFull =
            lo * m + d

        carry =
            floor (toFloat loFull / toFloat two32)

        hiLow16 =
            Bitwise.and hi 0xFFFF

        hiHigh16 =
            Bitwise.shiftRightZfBy 16 hi

        -- hi * m + carry, modulo 2^32, done in two 16-bit halves.
        newLow =
            hiLow16 * m + carry

        newHigh =
            Bitwise.and (hiHigh16 * m + floor (toFloat newLow / 65536)) 0xFFFF
    in
    ( u32 (newHigh * 65536 + Bitwise.and newLow 0xFFFF), loFull - carry * two32 )


hexValue : Char -> Int
hexValue c =
    let
        code =
            Char.toCode c
    in
    if code <= 0x39 then
        code - 0x30

    else if code <= 0x46 then
        code - 0x37

    else
        code - 0x57
