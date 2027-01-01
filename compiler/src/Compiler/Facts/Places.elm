module Compiler.Facts.Places exposing
    ( wordAt, byteAt, shortAt, laneAt, bigAt
    , v, numbers, afterNumbers, text, name, memberHash, typeRow
    , hashAt, noHashAt
    , words, lanes, bytesFrom, rising
    , RowRead(..), stored
    , vWidth, numbersWidth, numbersE, hashE, storedE, storedWidth, rowWidth
    , hexToInt, intToHex
    )

{-| Reads at a position of the bytes of a facts file (`Compiler.Facts.UnitFile`, `Compiler.Facts.IndexFile`), and the encoders of what these read.

Every read is at a position of the whole bytes (`Fast`) and fails outside them. A reader that goes on from where it ended returns the position after what it
read and then the value, as the readers of `Fast` do. After a failed read the position is `Fast.bad`, which stays beyond every file when something is added
to it, so a chain of reads is checked once, at its end. No reader takes a piece of the bytes and decodes inside it.

`v` is a number of 7 bits a byte, low bits first (`Utils.Bytes.Encode.uintV`), a _list_ is a `v` count and that many `v`, a _name_ is 13 bytes
(`Parts.nameE`), a _hash_ is 16 bytes, four numbers of 32 bits big end first, and a _lane_ is half of a name as a float of 64 bits.

@docs wordAt, byteAt, shortAt, laneAt, bigAt
@docs v, numbers, afterNumbers, text, name, memberHash, typeRow
@docs hashAt, noHashAt
@docs words, lanes, bytesFrom, rising
@docs RowRead, stored
@docs vWidth, numbersWidth, numbersE, hashE, storedE, storedWidth, rowWidth
@docs hexToInt, intToHex

-}

import Bitwise
import Bytes exposing (Bytes, Endianness(..))
import Bytes.Encode as BE
import Compiler.Facts.Parts exposing (Name, Stored)
import Compiler.Monomorphize.Solver.SpecCodec exposing (Row(..))
import Fast
import Utils.Bytes.Encode as UE



-- ====== ONE NUMBER ======


{-| The number of 32 bits at a position, little end first. Outside the bytes it is `Fast.bad`, with which a comparison with a position or a count of a file
fails.
-}
wordAt : Bytes -> Int -> Int
wordAt bytes at =
    let
        ( after, n ) =
            Fast.unsignedInt32 LE bytes at
    in
    if after >= Fast.bad then
        Fast.bad

    else
        n


{-| The byte at a position, or `Fast.bad` outside the bytes.
-}
byteAt : Bytes -> Int -> Int
byteAt bytes at =
    let
        ( after, n ) =
            Fast.unsignedInt8 bytes at
    in
    if after >= Fast.bad then
        Fast.bad

    else
        n


{-| The number of 16 bits at a position, little end first, or `Fast.bad` outside the bytes.
-}
shortAt : Bytes -> Int -> Int
shortAt bytes at =
    let
        ( after, n ) =
            Fast.unsignedInt16 LE bytes at
    in
    if after >= Fast.bad then
        Fast.bad

    else
        n


{-| The lane at a position: a whole number from 0 to below 2^52 that is written as a float of 64 bits. It is -1 for anything else that the eight bytes
may hold, and outside the bytes. No lane of a name is -1, so such a lane is equal to none.
-}
laneAt : Bytes -> Int -> Int
laneAt bytes at =
    let
        ( after, x ) =
            Fast.float64 LE bytes at
    in
    if after < Fast.bad && x >= 0 && x < 4503599627370496 then
        -- `round` and not `truncate`, which cuts to 32 bits when the compiler runs as JavaScript.
        round x

    else
        -1


{-| The number of 32 bits at a position, big end first. It is 0 outside the bytes.
-}
bigAt : Bytes -> Int -> Int
bigAt bytes at =
    Tuple.second (Fast.unsignedInt32 BE bytes at)



-- ====== NUMBERS OF 7 BITS A BYTE ======


{-| A number of 7 bits a byte. Two bytes are read at once, the low one being the first byte of the number; where fewer than two are left it is read a
byte at a time. It takes five bytes at most, as `Utils.Bytes.Decode.uintV` does.
-}
v : Bytes -> Int -> ( Int, Int )
v bytes at =
    let
        ( after, two ) =
            Fast.unsignedInt16 LE bytes at
    in
    if after >= Fast.bad then
        vSlow bytes at

    else
        let
            low : Int
            low =
                Bitwise.and 255 two
        in
        if low < 128 then
            ( at + 1, low )

        else if two < 32768 then
            ( at + 2, low - 128 + Bitwise.shiftRightZfBy 8 two * 128 )

        else
            vMore bytes (low - 128 + (Bitwise.shiftRightZfBy 8 two - 128) * 128) 16384 (at + 2) 2


vSlow : Bytes -> Int -> ( Int, Int )
vSlow bytes at =
    let
        ( after, byte ) =
            Fast.unsignedInt8 bytes at
    in
    if after >= Fast.bad then
        ( Fast.bad, 0 )

    else if byte < 128 then
        ( after, byte )

    else
        vMore bytes (byte - 128) 128 after 1


{-| The rest of a number of which `read` bytes were read, with their value in `acc`. The next byte counts `scale` times.
-}
vMore : Bytes -> Int -> Int -> Int -> Int -> ( Int, Int )
vMore bytes acc scale at read =
    let
        ( after, byte ) =
            Fast.unsignedInt8 bytes at
    in
    if after >= Fast.bad then
        ( Fast.bad, 0 )

    else if byte < 128 then
        ( after, acc + byte * scale )

    else if read >= 4 then
        ( Fast.bad, 0 )

    else
        vMore bytes (acc + (byte - 128) * scale) (scale * 128) after (read + 1)


{-| A list of numbers: its length and then its numbers. A list of up to 32 numbers is read by plain recursion, so it is made in order and nothing is
reversed. A count that damaged bytes made large ends at the first read that fails, which is at the end of the bytes at the latest.
-}
numbers : Bytes -> Int -> ( Int, List Int )
numbers bytes at =
    let
        ( after, count ) =
            v bytes at
    in
    if count <= 32 then
        numbersShort bytes count after

    else
        numbersLong bytes count after []


numbersShort : Bytes -> Int -> Int -> ( Int, List Int )
numbersShort bytes left at =
    if left <= 0 then
        ( at, [] )

    else
        let
            ( after, x ) =
                v bytes at
        in
        if after >= Fast.bad then
            ( Fast.bad, [] )

        else
            let
                ( end, rest ) =
                    numbersShort bytes (left - 1) after
            in
            if end >= Fast.bad then
                ( Fast.bad, [] )

            else
                ( end, x :: rest )


numbersLong : Bytes -> Int -> Int -> List Int -> ( Int, List Int )
numbersLong bytes left at acc =
    if left <= 0 then
        ( at, List.reverse acc )

    else if at >= Fast.bad then
        ( Fast.bad, [] )

    else
        let
            ( after, x ) =
                v bytes at
        in
        numbersLong bytes (left - 1) after (x :: acc)


{-| The position after a list of numbers.
-}
afterNumbers : Bytes -> Int -> Int
afterNumbers bytes at =
    let
        ( after, count ) =
            v bytes at
    in
    afterSome bytes count after


afterSome : Bytes -> Int -> Int -> Int
afterSome bytes left at =
    if left <= 0 then
        at

    else if at >= Fast.bad then
        Fast.bad

    else
        afterSome bytes (left - 1) (Tuple.first (v bytes at))


{-| A text: its width as a `v` and then its bytes, which must be UTF-8.
-}
text : Bytes -> Int -> ( Int, String )
text bytes at =
    let
        ( after, width ) =
            v bytes at
    in
    Fast.string width bytes after


{-| The name in the 13 bytes at a position (`Parts.nameE`).
-}
name : Bytes -> Int -> ( Int, Name )
name bytes at =
    let
        ( after, top ) =
            Fast.unsignedInt8 bytes (at + 12)
    in
    if after >= Fast.bad then
        ( Fast.bad, ( -1, -1 ) )

    else
        let
            high : Int
            high =
                top * 4294967296 + wordAt bytes (at + 8)
        in
        ( after, ( (high // 1048576) * 4294967296 + wordAt bytes at, modBy 1048576 high * 4294967296 + wordAt bytes (at + 4) ) )


{-| The hash of a member of a lambda set, as two `v` (`Parts.memberHashE`).
-}
memberHash : Bytes -> Int -> ( Int, Int )
memberHash bytes at =
    let
        ( o1, high ) =
            v bytes at

        ( o2, low ) =
            v bytes o1
    in
    ( o2, high * 67108864 + low )


{-| A type row: `v` tag, list of numbers, list of strings, list of type rows.
-}
typeRow : Bytes -> Int -> ( Int, Row )
typeRow bytes at =
    let
        ( o1, tag ) =
            v bytes at

        ( o2, nums ) =
            numbers bytes o1

        ( o3, strings ) =
            numbers bytes o2

        ( o4, kids ) =
            numbers bytes o3
    in
    ( o4, Row tag nums strings kids )



-- ====== HASHES ======


{-| The hash in the 16 bytes at a position, as 32 hex digits.
-}
hashAt : Bytes -> Int -> String
hashAt bytes at =
    String.concat [ intToHex (bigAt bytes at), intToHex (bigAt bytes (at + 4)), intToHex (bigAt bytes (at + 8)), intToHex (bigAt bytes (at + 12)) ]


{-| Tells whether the 16 bytes at a position are zeros.
-}
noHashAt : Bytes -> Int -> Bool
noHashAt bytes at =
    wordAt bytes at == 0 && wordAt bytes (at + 4) == 0 && wordAt bytes (at + 8) == 0 && wordAt bytes (at + 12) == 0



-- ====== COLUMNS ======
--
-- A column is a run of numbers of one width. Its readers take where it starts and how many numbers it has, and the caller has checked that it lies
-- inside the bytes. They read from the last number to the first, so the list is made in order and nothing is reversed.


{-| `count` numbers of 32 bits from a position.
-}
words : Bytes -> Int -> Int -> List Int
words bytes at count =
    wordsFrom bytes at count []


wordsFrom : Bytes -> Int -> Int -> List Int -> List Int
wordsFrom bytes at left acc =
    if left <= 0 then
        acc

    else
        wordsFrom bytes at (left - 1) (wordAt bytes (at + 4 * (left - 1)) :: acc)


{-| `count` lanes from a position.
-}
lanes : Bytes -> Int -> Int -> List Int
lanes bytes at count =
    lanesFrom bytes at count []


lanesFrom : Bytes -> Int -> Int -> List Int -> List Int
lanesFrom bytes at left acc =
    if left <= 0 then
        acc

    else
        lanesFrom bytes at (left - 1) (laneAt bytes (at + 8 * (left - 1)) :: acc)


{-| `count` bytes from a position, as numbers.
-}
bytesFrom : Bytes -> Int -> Int -> List Int
bytesFrom bytes at count =
    bytesGo bytes at count []


bytesGo : Bytes -> Int -> Int -> List Int -> List Int
bytesGo bytes at left acc =
    if left <= 0 then
        acc

    else
        bytesGo bytes at (left - 1) (byteAt bytes (at + left - 1) :: acc)


{-| Tells whether the `count` numbers of 32 bits from a position never fall, start at `from` or above, and end at `to` exactly. A column of no numbers
is right when `from` is `to`.
-}
rising : Bytes -> Int -> Int -> Int -> Int -> Bool
rising bytes at count from to =
    if count <= 0 then
        from == to

    else
        let
            next : Int
            next =
                wordAt bytes at
        in
        if next >= from && next <= to then
            rising bytes (at + 4) (count - 1) next to

        else
            False



-- ====== A STORED ROW ======


{-| What a read of a row gives: the function has no such row, the row, or bytes that are no row.
-}
type RowRead
    = Absent
    | Present Stored
    | Unreadable


{-| The row that starts at `at` and ends at `end`, which must be inside the bytes. The first byte must say what follows, as `storedE` writes it: a
list that it announces is not empty, and a count of type variables not 0. It is never `Absent`.
-}
stored : Bytes -> Int -> Int -> RowRead
stored bytes at end =
    let
        ( o0, has ) =
            Fast.unsignedInt8 bytes at
    in
    if o0 >= Fast.bad || has > 7 then
        Unreadable

    else
        let
            ( o1, rows ) =
                numbers bytes o0

            ( o2, specs ) =
                numbers bytes o1

            ( o3, strings ) =
                if Bitwise.and 1 has /= 0 then
                    numbers bytes o2

                else
                    ( o2, [] )

            ( o4, lambdas ) =
                if Bitwise.and 2 has /= 0 then
                    numbers bytes o3

                else
                    ( o3, [] )

            ( o5, vars ) =
                if has >= 4 then
                    v bytes o4

                else
                    ( o4, 0 )

            ( o6, width ) =
                v bytes o5
        in
        -- A failed read leaves a position beyond the file, which is not `end`.
        if o6 + width /= end || (Bitwise.and 1 has /= 0) == List.isEmpty strings || (Bitwise.and 2 has /= 0) == List.isEmpty lambdas || (has >= 4) == (vars == 0) then
            Unreadable

        else
            let
                -- The blob ends at `end`, which is inside the bytes.
                ( after, blob ) =
                    Fast.bytes width bytes o6
            in
            if after >= Fast.bad then
                Unreadable

            else
                Present { rows = rows, strings = strings, specs = specs, lambdas = lambdas, vars = vars, blob = blob }



-- ====== WRITING ======


{-| The width of a `v`.
-}
vWidth : Int -> Int
vWidth n =
    if n < 128 then
        1

    else if n < 16384 then
        2

    else if n < 2097152 then
        3

    else if n < 268435456 then
        4

    else
        5


{-| The width of a list of numbers.
-}
numbersWidth : List Int -> Int
numbersWidth xs =
    List.foldl (\x n -> n + vWidth x) (vWidth (List.length xs)) xs


{-| Writes a list of numbers.
-}
numbersE : List Int -> BE.Encoder
numbersE xs =
    BE.sequence (UE.uintV (List.length xs) :: List.map UE.uintV xs)


{-| The width of a type row.
-}
rowWidth : Row -> Int
rowWidth (Row tag nums strings kids) =
    vWidth tag + numbersWidth nums + numbersWidth strings + numbersWidth kids


{-| Writes a hash of 32 hex digits in 16 bytes, and zeros for the empty text.
-}
hashE : String -> BE.Encoder
hashE hash =
    if hash == "" then
        BE.sequence [ BE.unsignedInt32 BE 0, BE.unsignedInt32 BE 0, BE.unsignedInt32 BE 0, BE.unsignedInt32 BE 0 ]

    else
        BE.sequence (List.map (\at -> BE.unsignedInt32 BE (hexToInt (String.slice at (at + 8) hash))) [ 0, 8, 16, 24 ])


{-| Writes a row: one byte (1 strings, 2 lambdas, 4 vars), list of type rows, list of names, then if the byte says so list of strings, list of lambdas,
`v` vars; then `v` width and the blob.
-}
storedE : Stored -> BE.Encoder
storedE item =
    let
        strings : Bool
        strings =
            not (List.isEmpty item.strings)

        lambdas : Bool
        lambdas =
            not (List.isEmpty item.lambdas)

        vars : Bool
        vars =
            item.vars /= 0

        optional : Bool -> BE.Encoder -> List BE.Encoder -> List BE.Encoder
        optional there encoder rest =
            if there then
                encoder :: rest

            else
                rest
    in
    BE.sequence
        (BE.unsignedInt8 (flag 1 strings + flag 2 lambdas + flag 4 vars)
            :: numbersE item.rows
            :: numbersE item.specs
            :: optional strings
                (numbersE item.strings)
                (optional lambdas
                    (numbersE item.lambdas)
                    (optional vars
                        (UE.uintV item.vars)
                        [ UE.uintV (Bytes.width item.blob), BE.bytes item.blob ]
                    )
                )
        )


{-| The width of a row as `storedE` writes it.
-}
storedWidth : Stored -> Int
storedWidth item =
    let
        blob : Int
        blob =
            Bytes.width item.blob

        optional : List Int -> Int
        optional xs =
            if List.isEmpty xs then
                0

            else
                numbersWidth xs
    in
    1
        + numbersWidth item.rows
        + numbersWidth item.specs
        + optional item.strings
        + optional item.lambdas
        + (if item.vars /= 0 then
            vWidth item.vars

           else
            0
          )
        + vWidth blob
        + blob


flag : Int -> Bool -> Int
flag bit there =
    if there then
        bit

    else
        0


{-| Reads a number written in hex digits, small letters.
-}
hexToInt : String -> Int
hexToInt =
    String.foldl
        (\c n ->
            let
                code : Int
                code =
                    Char.toCode c
            in
            16
                * n
                + (if code >= 97 then
                    code - 87

                   else
                    code - 48
                  )
        )
        0


{-| Writes a number below 2^32 with eight hex digits.
-}
intToHex : Int -> String
intToHex n0 =
    let
        go : Int -> Int -> String -> String
        go left n acc =
            if left == 0 then
                acc

            else
                go (left - 1) (n // 16) (String.cons (digit (modBy 16 n)) acc)

        digit : Int -> Char
        digit d =
            if d < 10 then
                Char.fromCode (48 + d)

            else
                Char.fromCode (87 + d)
    in
    go 8 n0 ""
