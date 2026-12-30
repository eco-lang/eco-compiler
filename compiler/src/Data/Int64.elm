module Data.Int64 exposing (hostIs64, toWords, fromWords, fromLiteral, fromLiteralNearest, literalToFloat)

{-| The compiler must read an integer literal the same way whatever it runs on,
and not every host can hold the literal's value in an `Int`. This module does
the arithmetic in pieces that every host holds exactly.

A _host_ is what runs the compiler. Natively and on the JVM, `Int` is a signed
64-bit integer and `Bitwise` works on 64 bits. Under JavaScript, `Int` is a
double, which holds every integer exactly only up to 2^53, and `Bitwise` works
on 32 bits.

At type `Int`, a literal's value is its digits taken modulo 2^64 and read as
two's complement, so `0xFFFFFFFFFFFFFFFF` is `-1`. The module computes it as two
unsigned 32-bit _words_ `( hi, lo )`, which every host holds exactly.
`fromLiteral` then gives an `Int` only where the host can hold the value, and
`fromLiteralNearest` rounds where it cannot.

At type `Float`, a literal's value is its exact value, however large, rounded
once to the nearest Float (`literalToFloat`). For a literal of 2^63 or more that
is not `toFloat` of its `Int` value, which has wrapped.

@docs hostIs64, toWords, fromWords, fromLiteral, fromLiteralNearest, literalToFloat

-}

import Bitwise


{-| Whether the host's `Int` is a 64-bit integer (native and the JVM) rather than
a double (JavaScript). The test is a shift by 32: JavaScript takes the count
modulo 32, so it leaves `1` unchanged, and the other hosts take it modulo 64.
-}
hostIs64 : Bool
hostIs64 =
    Bitwise.shiftLeftBy 32 1 /= 1


{-| 2^32, the number of values one word can have.
-}
two32 : Int
two32 =
    4294967296


{-| Returns the low 32 bits of `x` as an unsigned number, on every host.
-}
u32 : Int -> Int
u32 x =
    Bitwise.shiftRightZfBy 0 (Bitwise.and x 0xFFFFFFFF)


{-| Returns `value` as its 64-bit two's complement, split into an unsigned high
and low word. Under JavaScript, `value` must lie within the signed 64-bit range,
which a double can exceed.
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
with more than 53 significant bits). Both words must be unsigned 32-bit numbers.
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
cannot hold that value exactly. The text is assumed well formed: digits only,
after a lower-case `0x` if hexadecimal.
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
double nearest to it). The text is assumed well formed, as for `fromLiteral`.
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


{-| Returns the literal's digits modulo 2^64, as unsigned 32-bit words
`( hi, lo )`.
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
`"9007199254740995"` is 2^53 + 4. A value that rounds beyond the Float range
gives `Infinity`. The text is assumed well formed, as for `fromLiteral`.

The digits are accumulated into a natural number held as 24-bit pieces, called
limbs, and the rounding is done on its bits. No step before the rounding needs
an `Int` of 2^29 or more, so every host computes it exactly.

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


{-| 2^24, one more than the largest value of a limb. A limb times 16, plus a
carry, is still small enough for every host to hold exactly.
-}
limbBase : Int
limbBase =
    16777216


{-| Returns `limbs * m + d`, where `limbs` is a natural number held least
significant limb first, with the empty list for 0. The result is held the same
way. `m` is a literal's base, 10 or 16, and `d` one of its digits.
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


{-| Returns the 24 bits of a limb, most significant first.
-}
limbBits : Int -> List Int
limbBits limb =
    List.map (\i -> Bitwise.and (Bitwise.shiftRightZfBy i limb) 1) (List.range 0 23 |> List.reverse)


{-| Returns `bits` from its first 1 onwards, or the empty list when it has none.
-}
dropLeadingZeros : List Int -> List Int
dropLeadingZeros bits =
    case bits of
        0 :: rest ->
            dropLeadingZeros rest

        _ ->
            bits


{-| Returns the Float nearest to the natural number whose bits are given, most
significant first and starting with a 1 (or empty, for 0). Ties go to the even
significand.

The first 53 bits are the significand and the next is the rounding bit. A 1 in
the rounding bit alone is a tie; any 1 after it puts the number above the
halfway point.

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
        -- Scaling by a power of two does not round again; too large a value becomes Infinity.
        rounded * (2 ^ toFloat (width - 53))


{-| Returns `( hi, lo ) * m + d` modulo 2^64, for `m` and `d` below 2^5. Every
intermediate is below 2^37, which every host holds exactly.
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


{-| Returns the value of a hexadecimal digit, in upper or lower case. Any other
character gives a meaningless number.
-}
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
