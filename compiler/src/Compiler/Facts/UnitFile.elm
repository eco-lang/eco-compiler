module Compiler.Facts.UnitFile exposing
    ( format, File, open, partOf, decode, encode
    , specCount, nameCount, stringCount, typeRowCount, hoistedOf, labelOf, unitOf
    , nameAt, symbolAt, Function, functionAt, Later, laterAt
    , Kind(..), kinds, RowRead(..), rowAt
    , stringAt, typeRowAt
    , Tail, tailOf
    )

{-| The file with the facts of one part of the program (`Compiler.Facts.Parts.Part`), laid out so that a build reads of it only what it asks
for: a function by its position, a string and a type row by their numbers.

Positions count from the start of the bytes. A number is 32 bits, little end first, unless said. `v` is a number of 7 bits a byte, low bits first
(`Utils.Bytes.Encode.uintV`), a _list_ is a `v` count and that many `v`, a _name_ is 13 bytes (`Parts.nameE`), and a _hash_ is 16 bytes, four numbers
of 32 bits big end first.

    head, 52 bytes
       0  format      9
       4  specs       the functions of the part
       8  names       its own functions first, in their order, then every other function that the file names
      12  strings
      16  type rows
      20  hoisted     constants moved out of functions
      24  label       the number of the string that is the label of the part; label + 1 + specs = strings
      28  flags       1: the unit has a key
      32  unit key    a hash, zeros when the unit has none
      48  tail        where the tail starts
    names             13 bytes each
    directory         112 bytes for each function, see below
    string positions  where each string starts, and where the last ends
    row positions     where each type row starts, and where the last ends
    string bytes      UTF-8. First the strings that rows and the tail name, then the label, then the symbol of each function in order
    row bytes         a type row is `v` tag, list of numbers, list of strings, list of type rows
    areas             one for each function, in order
    tail              to the end of the file

    directory record, 112 bytes
       0  symbol      a string, always label + 1 + position
       4  offers      four names: source, inline, optimize, emit
      56  flags       1: there is a hash of the slice
      60  slice       a hash, zeros when there is none
      76  row places  eight positions: source, inline, optimize, closures, emit, adds, graph, chain; 0 where the function has no such row
     108  lists       where the area of the function starts

    area of a function
       six lists of positions in the names: inlined, copies, called, before, final, stamped
       the rows that it has, in the order of the directory. A row is one byte (1 strings, 2 lambdas, 4 vars), list of type rows, list of names,
       then if the byte says so list of strings, list of lambdas (strings), `v` vars; then `v` width and the blob

    tail
       asks (`v` count; each: the label of the other part as `v` width and UTF-8, list of names, a name as the hash of the values), through (list),
       layouts (list), the hash of the layouts (a name), erasures (list), tested (list), members (`v` count; each `v` type row, `v` string)

Every part of the file starts where the one before it ends, and nothing is between them.

**Damaged bytes.** The store checks the hash of a file before any of it is read here, so what follows is about bytes whose hash is right and whose
content is not what `encode` writes. `open` reads the head and checks that every table lies inside the bytes: after it no count of the head is larger than
a quarter of the width of the file. A read by position checks what it reads against the directory: a string and a type row must lie where their tables
say and in the order of the tables, a type row must name only rows before it, the lists of a function must end where its first row starts, and a row
must end where the next one starts or where the area ends. What does not fit is `Nothing`, and for a row `Unreadable`, which is not the answer for a function that has no such row (`Absent`).
`partOf` reads everything, so it gives a part only for bytes in which all of this holds and the tail ends with the file. A number or a mark that can be
written in two ways is read in the way that `encode` writes it only, so the bytes that give a part are those that `encode` gives for it. The exception
is a string, which is taken as it is: bytes that are no UTF-8 are not found.

Every read is at a position of the whole bytes (`Fast`), which fails outside them. The one exception is the blob of a row, which is cut out as bytes
once its end is known to lie inside the file. No reader takes a piece of the bytes and decodes inside it: `Bytes.Decode.bytes` of `elm/bytes` checks a
width against the buffer that the bytes are a view of, not against the view.

@docs format, File, open, partOf, decode, encode
@docs specCount, nameCount, stringCount, typeRowCount, hoistedOf, labelOf, unitOf
@docs nameAt, symbolAt, Function, functionAt, Later, laterAt
@docs Kind, kinds, RowRead, rowAt
@docs stringAt, typeRowAt
@docs Tail, tailOf

-}

import Bitwise
import Bytes exposing (Bytes, Endianness(..))
import Bytes.Encode as BE
import Compiler.Facts.Parts as Parts exposing (Name, Offers, Part, SpecRows, Stored)
import Compiler.Monomorphize.Solver.SpecCodec as Codec exposing (Row(..))
import Fast
import Utils.Bytes.Encode as UE


{-| The version of this file. It has to change with the layout and with that of a row (`Compiler.Facts.Rows`).
-}
format : Int
format =
    9


headWidth : Int
headWidth =
    52


nameWidth : Int
nameWidth =
    13


recordWidth : Int
recordWidth =
    112


{-| Where a directory record has the flags of its slice, its eight row places and the place of its lists.
-}
sliceFlagsIn : Int
sliceFlagsIn =
    56


placesIn : Int
placesIn =
    76


listsIn : Int
listsIn =
    108



-- ====== READS AT A POSITION ======
--
-- A reader that goes on from where it ended returns the position after what it read and then the value, as the readers of `Fast` do. After a failed
-- read the position is `Fast.bad`, which stays beyond every file when something is added to it, so a chain of reads is checked once, at its end.


{-| The number of 32 bits at a position. Outside the bytes it is `Fast.bad`, with which a comparison with a position or a count of the file fails.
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


{-| A number of 7 bits a byte. Two bytes are read at once, the low one being the first byte of the number; where fewer than two are left it is read a
byte at a time. It takes five bytes at most, as `Utils.Bytes.Decode.uintV` does, and it must be written as `Utils.Bytes.Encode.uintV` writes it, in as
few bytes as it needs: a number of several bytes whose last byte is 0 is not read. So a number has one way to be written.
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

        else if two < 256 then
            ( Fast.bad, 0 )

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
    if after >= Fast.bad || byte == 0 then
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


{-| The hash in the 16 bytes at a position, as 32 hex digits.
-}
hashAt : Bytes -> Int -> String
hashAt bytes at =
    String.concat [ intToHex (bigAt bytes at), intToHex (bigAt bytes (at + 4)), intToHex (bigAt bytes (at + 8)), intToHex (bigAt bytes (at + 12)) ]


bigAt : Bytes -> Int -> Int
bigAt bytes at =
    Tuple.second (Fast.unsignedInt32 BE bytes at)


{-| Tells whether the 16 bytes at a position are zeros.
-}
noHashAt : Bytes -> Int -> Bool
noHashAt bytes at =
    wordAt bytes at == 0 && wordAt bytes (at + 4) == 0 && wordAt bytes (at + 8) == 0 && wordAt bytes (at + 12) == 0


{-| The hash that the flags at `flagsAt` say is in the 16 bytes after them, or an empty text when they say that there is none. It is `Nothing` for flags
that `encode` does not write, and for bytes where there is to be no hash.
-}
maybeHashAt : Bytes -> Int -> Maybe String
maybeHashAt bytes flagsAt =
    let
        flags : Int
        flags =
            wordAt bytes flagsAt
    in
    if flags == 1 then
        Just (hashAt bytes (flagsAt + 4))

    else if flags == 0 && noHashAt bytes (flagsAt + 4) then
        Just ""

    else
        Nothing



-- ====== A FILE ======


{-| A file that `open` has checked: its bytes, the numbers of its head, and where its tables are.
-}
type File
    = File Opened


{-| `textAt` is where the bytes of the strings start, `typesAt` where those of the type rows start, and `areasAt` where the areas start.
-}
type alias Opened =
    { bytes : Bytes
    , specs : Int
    , names : Int
    , strings : Int
    , rows : Int
    , hoisted : Int
    , label : Int
    , tailAt : Int
    , dirAt : Int
    , stringsAt : Int
    , rowsAt : Int
    , textAt : Int
    , typesAt : Int
    , areasAt : Int
    }


{-| Opens a file: reads its head and checks that its tables are inside the bytes, one after the other, and that its counts agree. Every count is
then at most a quarter of the width of the bytes, so nothing that walks a table runs long on damaged bytes. Nothing else is read.
-}
open : Bytes -> Maybe File
open bytes =
    if Bytes.width bytes < headWidth then
        Nothing

    else
        let
            specs : Int
            specs =
                wordAt bytes 4

            names : Int
            names =
                wordAt bytes 8

            strings : Int
            strings =
                wordAt bytes 12

            rows : Int
            rows =
                wordAt bytes 16

            label : Int
            label =
                wordAt bytes 24

            tailAt : Int
            tailAt =
                wordAt bytes 48

            dirAt : Int
            dirAt =
                headWidth + nameWidth * names

            stringsAt : Int
            stringsAt =
                dirAt + recordWidth * specs

            rowsAt : Int
            rowsAt =
                stringsAt + 4 * (strings + 1)

            textAt : Int
            textAt =
                rowsAt + 4 * (rows + 1)
        in
        if wordAt bytes 0 /= format || tailAt > Bytes.width bytes || textAt > tailAt || specs > names || label + 1 + specs /= strings || maybeHashAt bytes 28 == Nothing then
            Nothing

        else
            -- The four tables are inside the bytes, so these reads are.
            let
                typesAt : Int
                typesAt =
                    wordAt bytes (rowsAt - 4)

                areasAt : Int
                areasAt =
                    wordAt bytes (textAt - 4)

                firstArea : Int
                firstArea =
                    if specs > 0 then
                        wordAt bytes (dirAt + listsIn)

                    else
                        tailAt
            in
            if wordAt bytes stringsAt == textAt && textAt <= typesAt && wordAt bytes rowsAt == typesAt && typesAt <= areasAt && areasAt <= tailAt && firstArea == areasAt then
                Just
                    (File
                        { bytes = bytes
                        , specs = specs
                        , names = names
                        , strings = strings
                        , rows = rows
                        , hoisted = wordAt bytes 20
                        , label = label
                        , tailAt = tailAt
                        , dirAt = dirAt
                        , stringsAt = stringsAt
                        , rowsAt = rowsAt
                        , textAt = textAt
                        , typesAt = typesAt
                        , areasAt = areasAt
                        }
                    )

            else
                Nothing


{-| The number of functions of the part.
-}
specCount : File -> Int
specCount (File file) =
    file.specs


{-| The number of names: those of the part's own functions and of the others that the file names.
-}
nameCount : File -> Int
nameCount (File file) =
    file.names


{-| The number of strings that rows and the tail name. The label and the symbols come after them.
-}
stringCount : File -> Int
stringCount (File file) =
    file.label


{-| The number of type rows.
-}
typeRowCount : File -> Int
typeRowCount (File file) =
    file.rows


{-| The number of constants of the part that were moved out of functions.
-}
hoistedOf : File -> Int
hoistedOf (File file) =
    file.hoisted


{-| The label of the part, or `Nothing` when it cannot be read.
-}
labelOf : File -> Maybe String
labelOf ((File file) as opened) =
    anyStringAt opened file.label


{-| The key of the unit, or an empty text for a part without a unit.
-}
unitOf : File -> String
unitOf (File file) =
    Maybe.withDefault "" (maybeHashAt file.bytes 28)


{-| A string that rows or the tail name, by its number.
-}
stringAt : File -> Int -> Maybe String
stringAt ((File file) as opened) i =
    if i >= file.label then
        Nothing

    else
        anyStringAt opened i


{-| Any string of the table: the label and the symbols too. It must lie among the bytes of the strings, and end at or after its start.
-}
anyStringAt : File -> Int -> Maybe String
anyStringAt (File file) i =
    if i < 0 || i >= file.strings then
        Nothing

    else
        let
            from : Int
            from =
                wordAt file.bytes (file.stringsAt + 4 * i)

            to : Int
            to =
                wordAt file.bytes (file.stringsAt + 4 * i + 4)
        in
        if from < file.textAt || to < from || to > file.typesAt then
            Nothing

        else
            let
                ( after, text ) =
                    Fast.string (to - from) file.bytes from
            in
            if after >= Fast.bad then
                Nothing

            else
                Just text


{-| A type row, by its number. It must lie among the bytes of the type rows, end where the table says, and name only rows before it: so a walk from a
row to the rows that it names ends.
-}
typeRowAt : File -> Int -> Maybe Row
typeRowAt (File file) i =
    if i < 0 || i >= file.rows then
        Nothing

    else
        let
            from : Int
            from =
                wordAt file.bytes (file.rowsAt + 4 * i)

            to : Int
            to =
                wordAt file.bytes (file.rowsAt + 4 * i + 4)
        in
        if from < file.typesAt || to > file.areasAt then
            Nothing

        else
            let
                ( o1, tag ) =
                    v file.bytes from

                ( o2, nums ) =
                    numbers file.bytes o1

                ( o3, strings ) =
                    numbers file.bytes o2

                ( o4, kids ) =
                    numbers file.bytes o3
            in
            if o4 == to && List.all (\kid -> kid < i) kids then
                Just (Row tag nums strings kids)

            else
                Nothing


{-| The name at a position of the names. The part's own functions have the first positions, in their order.
-}
nameAt : File -> Int -> Maybe Name
nameAt (File file) i =
    if i < 0 || i >= file.names then
        Nothing

    else
        -- The names are inside the bytes, so the read does not fail.
        Just (Tuple.second (name file.bytes (headWidth + nameWidth * i)))



-- ====== A FUNCTION ======


{-| What a build reads of a function beside its rows: the hashes of what others see of it, the hash of its slice (or an empty text), and the lists that
`Compiler.Facts.Load` takes (`Parts.SpecRows`).
-}
type alias Function =
    { offers : Offers
    , slice : String
    , inlined : List Int
    , copies : List Int
    , called : List Int
    }


{-| The other lists of a function (`Parts.SpecRows`).
-}
type alias Later =
    { before : List Int
    , final : List Int
    , stamped : List Int
    }


{-| The kinds of row that a function can have, in the order of the directory.
-}
type Kind
    = Source
    | Inline
    | Optimize
    | Closures
    | Emit
    | Adds
    | Graph
    | Chain


{-| All kinds, in the order of the directory.
-}
kinds : List Kind
kinds =
    [ Source, Inline, Optimize, Closures, Emit, Adds, Graph, Chain ]


placeOfKind : Kind -> Int
placeOfKind kind =
    case kind of
        Source ->
            0

        Inline ->
            1

        Optimize ->
            2

        Closures ->
            3

        Emit ->
            4

        Adds ->
            5

        Graph ->
            6

        Chain ->
            7


{-| What a file has of one kind of row of a function. `Unreadable` is for bytes that are not such a row: it never means that the function has none.
-}
type RowRead
    = Absent
    | Present Stored
    | Unreadable


{-| Where the area of the function at a position ends: where the next one starts, or the tail. The position must be one of the file.
-}
areaEnd : Opened -> Int -> Int
areaEnd file position =
    if position + 1 < file.specs then
        wordAt file.bytes (file.dirAt + recordWidth * (position + 1) + listsIn)

    else
        file.tailAt


{-| The place of the first row that the record at `record` has among the kinds from `place` on, or `end` when it has none of them.
-}
nextRow : Bytes -> Int -> Int -> Int -> Int
nextRow bytes record place end =
    if place > 7 then
        end

    else
        let
            at : Int
            at =
                wordAt bytes (record + placesIn + 4 * place)
        in
        if at /= 0 then
            at

        else
            nextRow bytes record (place + 1) end


{-| Where the lists of the function at a position start, if its record is as `encode` writes it: its symbol is the string that belongs to the
position, and its area lies among the areas.
-}
listsOf : Opened -> Int -> Maybe Int
listsOf file position =
    if position < 0 || position >= file.specs then
        Nothing

    else
        let
            record : Int
            record =
                file.dirAt + recordWidth * position

            lists : Int
            lists =
                wordAt file.bytes (record + listsIn)
        in
        if wordAt file.bytes record == file.label + 1 + position && lists >= file.areasAt && areaEnd file position <= file.tailAt then
            Just lists

        else
            Nothing


{-| The function at a position of the part: what it offers, its slice and three of its lists. It is `Nothing` for a position that the part does not
have, and when the record or the lists are not as `encode` writes them: all six lists are walked, and they must end where the first row of the
function starts, or its area ends.
-}
functionAt : File -> Int -> Maybe Function
functionAt (File file) position =
    case listsOf file position of
        Nothing ->
            Nothing

        Just lists ->
            let
                bytes : Bytes
                bytes =
                    file.bytes

                record : Int
                record =
                    file.dirAt + recordWidth * position

                ( o1, inlined ) =
                    numbers bytes lists

                ( o2, copies ) =
                    numbers bytes o1

                ( o3, called ) =
                    numbers bytes o2
            in
            if afterNumbers bytes (afterNumbers bytes (afterNumbers bytes o3)) /= nextRow bytes record 0 (areaEnd file position) then
                Nothing

            else
                Maybe.map
                    (\slice ->
                        { offers =
                            { source = Tuple.second (name bytes (record + 4))
                            , inline = Tuple.second (name bytes (record + 17))
                            , optimize = Tuple.second (name bytes (record + 30))
                            , emit = Tuple.second (name bytes (record + 43))
                            }
                        , slice = slice
                        , inlined = inlined
                        , copies = copies
                        , called = called
                        }
                    )
                    (maybeHashAt bytes (record + sliceFlagsIn))


{-| The lists of the function at a position that `functionAt` does not give, read as that reads the others.
-}
laterAt : File -> Int -> Maybe Later
laterAt (File file) position =
    case listsOf file position of
        Nothing ->
            Nothing

        Just lists ->
            let
                bytes : Bytes
                bytes =
                    file.bytes

                ( o4, before ) =
                    numbers bytes (afterNumbers bytes (afterNumbers bytes (afterNumbers bytes lists)))

                ( o5, final ) =
                    numbers bytes o4

                ( o6, stamped ) =
                    numbers bytes o5
            in
            if o6 /= nextRow bytes (file.dirAt + recordWidth * position) 0 (areaEnd file position) then
                Nothing

            else
                Just { before = before, final = final, stamped = stamped }


{-| The symbol of the function at a position of the part.
-}
symbolAt : File -> Int -> Maybe String
symbolAt ((File file) as opened) position =
    if position < 0 || position >= file.specs || wordAt file.bytes (file.dirAt + recordWidth * position) /= file.label + 1 + position then
        Nothing

    else
        anyStringAt opened (file.label + 1 + position)


{-| A row of the function at a position of the part. A row must lie among the areas and end where the next row of the function starts, or where the
area of the function ends.
-}
rowAt : File -> Int -> Kind -> RowRead
rowAt (File file) position kind =
    if position < 0 || position >= file.specs then
        Unreadable

    else
        let
            record : Int
            record =
                file.dirAt + recordWidth * position

            at : Int
            at =
                wordAt file.bytes (record + placesIn + 4 * placeOfKind kind)
        in
        if at == 0 then
            Absent

        else
            let
                end : Int
                end =
                    nextRow file.bytes record (placeOfKind kind + 1) (areaEnd file position)
            in
            if at < file.areasAt || end > file.tailAt then
                Unreadable

            else
                storedFrom file.bytes at end


{-| The row that starts at `at` and ends at `end`, which must be inside the bytes. The first byte must say what follows, as `encode` writes it: a
list that it announces is not empty, and a count of type variables not 0.
-}
storedFrom : Bytes -> Int -> Int -> RowRead
storedFrom bytes at end =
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



-- ====== THE TAIL ======


{-| What a part says after its functions (`Parts.Part`).
-}
type alias Tail =
    { asks : List Parts.Ask
    , through : List Int
    , layouts : List Int
    , layoutsHash : Name
    , erasures : List Int
    , tested : List Int
    , members : List ( Int, Int )
    }


{-| The tail of a file, or `Nothing` when it cannot be read or does not end with the file. The tail starts where the area of the last function ends,
so that area is read too, and must end there.
-}
tailOf : File -> Maybe Tail
tailOf ((File file) as opened) =
    if file.specs > 0 && not (areaFits opened (file.specs - 1)) then
        Nothing

    else
        tailFrom file


{-| Tells whether the lists and the rows of the function at a position can be read, which they can only if they fill its area.
-}
areaFits : File -> Int -> Bool
areaFits opened position =
    case functionAt opened position of
        Nothing ->
            False

        Just _ ->
            List.all (\kind -> readable (rowAt opened position kind)) kinds


readable : RowRead -> Bool
readable read =
    case read of
        Unreadable ->
            False

        _ ->
            True


tailFrom : Opened -> Maybe Tail
tailFrom file =
    let
        bytes : Bytes
        bytes =
            file.bytes

        ( o0, askCount ) =
            v bytes file.tailAt

        ( o1, asks ) =
            asksFrom bytes askCount o0 []

        ( o2, through ) =
            numbers bytes o1

        ( o3, layouts ) =
            numbers bytes o2

        ( o4, layoutsHash ) =
            name bytes o3

        ( o5, erasures ) =
            numbers bytes o4

        ( o6, tested ) =
            numbers bytes o5

        ( o7, memberCount ) =
            v bytes o6

        ( o8, members ) =
            membersFrom bytes memberCount o7 []
    in
    if o8 == Bytes.width bytes then
        Just { asks = asks, through = through, layouts = layouts, layoutsHash = layoutsHash, erasures = erasures, tested = tested, members = members }

    else
        Nothing


asksFrom : Bytes -> Int -> Int -> List Parts.Ask -> ( Int, List Parts.Ask )
asksFrom bytes left at acc =
    if left <= 0 then
        ( at, List.reverse acc )

    else if at >= Fast.bad then
        ( Fast.bad, [] )

    else
        let
            ( o1, width ) =
                v bytes at
        in
        if o1 + width > Bytes.width bytes then
            ( Fast.bad, [] )

        else
            let
                ( o2, label ) =
                    Fast.string width bytes o1

                ( o3, names ) =
                    numbers bytes o2

                ( o4, values ) =
                    name bytes o3
            in
            asksFrom bytes (left - 1) o4 ({ part = label, names = names, values = values } :: acc)


membersFrom : Bytes -> Int -> Int -> List ( Int, Int ) -> ( Int, List ( Int, Int ) )
membersFrom bytes left at acc =
    if left <= 0 then
        ( at, List.reverse acc )

    else if at >= Fast.bad then
        ( Fast.bad, [] )

    else
        let
            ( o1, member ) =
                v bytes at

            ( o2, origin ) =
                v bytes o1
        in
        membersFrom bytes (left - 1) o2 (( member, origin ) :: acc)



-- ====== A WHOLE PART ======


{-| Reads a whole file, or gives `Nothing` for bytes that `open` or `partOf` refuses.
-}
decode : Bytes -> Maybe Part
decode bytes =
    open bytes |> Maybe.andThen partOf


{-| Reads all of an opened file. Every string, type row and function is read by its position, so the checks of those reads hold for all of the file:
both position tables rise, every area starts where the one before it ends, and the tail ends with the file.
-}
partOf : File -> Maybe Part
partOf ((File file) as opened) =
    case ( allOf file.label (anyStringAt opened), allOf file.rows (typeRowAt opened), allOf file.specs (wholeAt opened) ) of
        ( Just strings, Just rows, Just specs ) ->
            case ( labelOf opened, tailFrom file ) of
                ( Just label, Just tail ) ->
                    Just
                        { label = label
                        , unit = unitOf opened
                        , hoisted = file.hoisted
                        , strings = strings
                        , rows = rows
                        , names = upTo file.names (\i -> Tuple.second (name file.bytes (headWidth + nameWidth * i)))
                        , specs = specs
                        , asks = tail.asks
                        , through = tail.through
                        , layouts = tail.layouts
                        , layoutsHash = tail.layoutsHash
                        , erasures = tail.erasures
                        , tested = tail.tested
                        , members = tail.members
                        }

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Everything that the file has of the function at a position.
-}
wholeAt : File -> Int -> Maybe SpecRows
wholeAt opened position =
    case ( symbolAt opened position, functionAt opened position, laterAt opened position ) of
        ( Just symbol, Just function, Just later ) ->
            case List.map (rowAt opened position >> maybeRow) kinds of
                [ Just source, Just inline, Just optimize, Just closures, Just emit, Just adds, Just graph, Just chain ] ->
                    Just
                        { symbol = symbol
                        , source = source
                        , inline = inline
                        , optimize = optimize
                        , closures = closures
                        , emit = emit
                        , adds = adds
                        , graph = graph
                        , chain = chain
                        , offers = function.offers
                        , slice = function.slice
                        , before = later.before
                        , inlined = function.inlined
                        , final = later.final
                        , stamped = later.stamped
                        , copies = function.copies
                        , called = function.called
                        }

                _ ->
                    Nothing

        _ ->
            Nothing


maybeRow : RowRead -> Maybe (Maybe Stored)
maybeRow read =
    case read of
        Absent ->
            Just Nothing

        Present row ->
            Just (Just row)

        Unreadable ->
            Nothing


{-| What `read` gives for each of the numbers below `count`, in order, or `Nothing` when it gives nothing for one of them.
-}
allOf : Int -> (Int -> Maybe a) -> Maybe (List a)
allOf count read =
    allFrom (count - 1) read []


allFrom : Int -> (Int -> Maybe a) -> List a -> Maybe (List a)
allFrom i read acc =
    if i < 0 then
        Just acc

    else
        case read i of
            Just a ->
                allFrom (i - 1) read (a :: acc)

            Nothing ->
                Nothing


upTo : Int -> (Int -> a) -> List a
upTo count f =
    upFrom (count - 1) f []


upFrom : Int -> (Int -> a) -> List a -> List a
upFrom i f acc =
    if i < 0 then
        acc

    else
        upFrom (i - 1) f (f i :: acc)



-- ====== WRITING ======


{-| The rows of a function in the order of the directory (`kinds`).
-}
rowsIn : SpecRows -> List (Maybe Stored)
rowsIn spec =
    [ spec.source, spec.inline, spec.optimize, spec.closures, spec.emit, spec.adds, spec.graph, spec.chain ]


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


numbersWidth : List Int -> Int
numbersWidth xs =
    List.foldl (\x n -> n + vWidth x) (vWidth (List.length xs)) xs


numbersE : List Int -> BE.Encoder
numbersE xs =
    BE.sequence (UE.uintV (List.length xs) :: List.map UE.uintV xs)


u32E : Int -> BE.Encoder
u32E =
    BE.unsignedInt32 LE


rowWidth : Row -> Int
rowWidth (Row tag nums strings kids) =
    vWidth tag + numbersWidth nums + numbersWidth strings + numbersWidth kids


{-| The width of a row as `storedW` writes it.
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


{-| Writes a hash of 32 hex digits in 16 bytes, and zeros for the empty text.
-}
hashE : String -> BE.Encoder
hashE hash =
    if hash == "" then
        BE.sequence [ BE.unsignedInt32 BE 0, BE.unsignedInt32 BE 0, BE.unsignedInt32 BE 0, BE.unsignedInt32 BE 0 ]

    else
        BE.sequence (List.map (\at -> BE.unsignedInt32 BE (hexToInt (String.slice at (at + 8) hash))) [ 0, 8, 16, 24 ])


{-| Writes the flags that say whether a hash follows.
-}
thereE : String -> BE.Encoder
thereE hash =
    u32E
        (if hash == "" then
            0

         else
            1
        )


{-| The positions of pieces that follow each other from a start, and the position after the last.
-}
positions : Int -> List Int -> ( List Int, Int )
positions start widths =
    List.foldl (\width ( acc, at ) -> ( at :: acc, at + width )) ( [], start ) widths
        |> Tuple.mapFirst List.reverse



-- ====== WRITING NUMBERS FOUR BYTES AT A TIME ======
--
-- An encoder for each number costs an object, a list cell and two visits by `Bytes.Encode.encode`, and most numbers are one byte. So the type rows and
-- the areas are written by gathering bytes into a word, with one encoder of 32 bits for four bytes. The state is two values that every function takes
-- and gives back: the encoders so far, newest first, and the bytes not yet in an encoder, low byte first, with their count above bit 32.


{-| Adds a byte.
-}
byteW : Int -> List BE.Encoder -> Int -> ( List BE.Encoder, Int )
byteW b es pending =
    let
        count : Int
        count =
            pending // 4294967296
    in
    if count == 3 then
        ( BE.unsignedInt32 LE (modBy 4294967296 pending + b * 16777216) :: es, 0 )

    else if count == 2 then
        ( es, pending + 4294967296 + b * 65536 )

    else if count == 1 then
        ( es, pending + 4294967296 + b * 256 )

    else
        ( es, 4294967296 + b )


{-| Adds a number of 7 bits a byte, as `Utils.Bytes.Encode.uintV` writes it.
-}
numW : Int -> List BE.Encoder -> Int -> ( List BE.Encoder, Int )
numW n es pending =
    if n < 128 then
        byteW n es pending

    else
        let
            ( es1, pending1 ) =
                byteW (128 + modBy 128 n) es pending
        in
        numW (n // 128) es1 pending1


{-| Adds a list of numbers: its length and its numbers.
-}
numbersW : List Int -> List BE.Encoder -> Int -> ( List BE.Encoder, Int )
numbersW xs es pending =
    let
        ( es1, pending1 ) =
            numW (List.length xs) es pending
    in
    numbersGoW xs es1 pending1


numbersGoW : List Int -> List BE.Encoder -> Int -> ( List BE.Encoder, Int )
numbersGoW xs es pending =
    case xs of
        [] ->
            ( es, pending )

        x :: rest ->
            let
                ( es1, pending1 ) =
                    numW x es pending
            in
            numbersGoW rest es1 pending1


{-| Puts the bytes that are not yet in an encoder into encoders. After it nothing is pending.
-}
flushW : List BE.Encoder -> Int -> List BE.Encoder
flushW es pending =
    let
        count : Int
        count =
            pending // 4294967296

        word : Int
        word =
            modBy 4294967296 pending
    in
    if count == 3 then
        BE.unsignedInt8 (word // 65536) :: BE.unsignedInt16 LE (modBy 65536 word) :: es

    else if count == 2 then
        BE.unsignedInt16 LE word :: es

    else if count == 1 then
        BE.unsignedInt8 word :: es

    else
        es


rowsW : List Row -> List BE.Encoder -> Int -> List BE.Encoder
rowsW rows es pending =
    case rows of
        [] ->
            flushW es pending

        (Row tag nums strings kids) :: rest ->
            let
                ( e1, p1 ) =
                    numW tag es pending

                ( e2, p2 ) =
                    numbersW nums e1 p1

                ( e3, p3 ) =
                    numbersW strings e2 p2

                ( e4, p4 ) =
                    numbersW kids e3 p3
            in
            rowsW rest e4 p4


{-| Adds a row, if there is one. The blob goes in as it is, after the bytes that were pending.
-}
storedW : Maybe Stored -> ( List BE.Encoder, Int ) -> ( List BE.Encoder, Int )
storedW maybeItem ( es, pending ) =
    case maybeItem of
        Nothing ->
            ( es, pending )

        Just item ->
            let
                strings : Bool
                strings =
                    not (List.isEmpty item.strings)

                lambdas : Bool
                lambdas =
                    not (List.isEmpty item.lambdas)

                flag : Int -> Bool -> Int
                flag bit there =
                    if there then
                        bit

                    else
                        0

                ( e1, p1 ) =
                    byteW (flag 1 strings + flag 2 lambdas + flag 4 (item.vars /= 0)) es pending

                ( e2, p2 ) =
                    numbersW item.rows e1 p1

                ( e3, p3 ) =
                    numbersW item.specs e2 p2

                ( e4, p4 ) =
                    if strings then
                        numbersW item.strings e3 p3

                    else
                        ( e3, p3 )

                ( e5, p5 ) =
                    if lambdas then
                        numbersW item.lambdas e4 p4

                    else
                        ( e4, p4 )

                ( e6, p6 ) =
                    if item.vars /= 0 then
                        numW item.vars e5 p5

                    else
                        ( e5, p5 )

                ( e7, p7 ) =
                    numW (Bytes.width item.blob) e6 p6
            in
            ( BE.bytes item.blob :: flushW e7 p7, 0 )


areasW : List SpecRows -> List BE.Encoder -> Int -> List BE.Encoder
areasW specs es pending =
    case specs of
        [] ->
            flushW es pending

        spec :: rest ->
            let
                ( e1, p1 ) =
                    numbersW spec.inlined es pending

                ( e2, p2 ) =
                    numbersW spec.copies e1 p1

                ( e3, p3 ) =
                    numbersW spec.called e2 p2

                ( e4, p4 ) =
                    numbersW spec.before e3 p3

                ( e5, p5 ) =
                    numbersW spec.final e4 p4

                ( e6, p6 ) =
                    numbersW spec.stamped e5 p5

                ( e7, p7 ) =
                    List.foldl storedW ( e6, p6 ) (rowsIn spec)
            in
            areasW rest e7 p7


{-| Where the area of each function starts and where each of its eight rows is (0 for one that it does not have), in the order of the functions, and
the position after the last area.
-}
placesOf : List SpecRows -> Int -> List ( Int, List Int ) -> ( List ( Int, List Int ), Int )
placesOf specs at acc =
    case specs of
        [] ->
            ( List.reverse acc, at )

        spec :: rest ->
            let
                place : Maybe Stored -> ( List Int, Int ) -> ( List Int, Int )
                place maybeItem ( sofar, here ) =
                    case maybeItem of
                        Just item ->
                            ( here :: sofar, here + storedWidth item )

                        Nothing ->
                            ( 0 :: sofar, here )

                ( placed, end ) =
                    List.foldl place
                        ( [], at + numbersWidth spec.inlined + numbersWidth spec.copies + numbersWidth spec.called + numbersWidth spec.before + numbersWidth spec.final + numbersWidth spec.stamped )
                        (rowsIn spec)
            in
            placesOf rest end (( at, List.reverse placed ) :: acc)


{-| Writes a part. The same part gives the same bytes.

Everything before the areas holds positions of what comes after it, so the widths are worked out first (`storedWidth`, `rowWidth`), and must be
those of the bytes that are then written. `partOf` reads back only a file in which they are.

-}
encode : Part -> Bytes
encode part =
    let
        specs : Int
        specs =
            List.length part.specs

        names : Int
        names =
            List.length part.names

        label : Int
        label =
            List.length part.strings

        strings : List String
        strings =
            part.strings ++ (part.label :: List.map .symbol part.specs)

        dirAt : Int
        dirAt =
            headWidth + nameWidth * names

        stringsAt : Int
        stringsAt =
            dirAt + recordWidth * specs

        rowsAt : Int
        rowsAt =
            stringsAt + 4 * (label + 1 + specs + 1)

        ( stringPositions, stringsEnd ) =
            positions (rowsAt + 4 * (List.length part.rows + 1)) (List.map BE.getStringWidth strings)

        ( rowPositions, rowsEnd ) =
            positions stringsEnd (List.map rowWidth part.rows)

        ( places, tailAt ) =
            placesOf part.specs rowsEnd []

        records : List BE.Encoder
        records =
            List.map3
                (\position spec ( lists, rows ) ->
                    BE.sequence
                        [ u32E (label + 1 + position)
                        , Parts.nameE spec.offers.source
                        , Parts.nameE spec.offers.inline
                        , Parts.nameE spec.offers.optimize
                        , Parts.nameE spec.offers.emit
                        , thereE spec.slice
                        , hashE spec.slice
                        , BE.sequence (List.map u32E rows)
                        , u32E lists
                        ]
                )
                (List.range 0 (specs - 1))
                part.specs
                places
    in
    BE.encode
        (BE.sequence
            [ u32E format
            , u32E specs
            , u32E names
            , u32E (label + 1 + specs)
            , u32E (List.length part.rows)
            , u32E part.hoisted
            , u32E label
            , thereE part.unit
            , hashE part.unit
            , u32E tailAt
            , BE.sequence (List.map Parts.nameE part.names)
            , BE.sequence records
            , BE.sequence (List.map u32E stringPositions)
            , u32E stringsEnd
            , BE.sequence (List.map u32E rowPositions)
            , u32E rowsEnd
            , BE.sequence (List.map BE.string strings)
            , BE.sequence (List.reverse (rowsW part.rows [] 0))
            , BE.sequence (List.reverse (areasW part.specs [] 0))
            , Codec.listE (\ask -> BE.sequence [ Codec.stringE ask.part, numbersE ask.names, Parts.nameE ask.values ]) part.asks
            , numbersE part.through
            , numbersE part.layouts
            , Parts.nameE part.layoutsHash
            , numbersE part.erasures
            , numbersE part.tested
            , Codec.listE (\( member, origin ) -> BE.sequence [ UE.uintV member, UE.uintV origin ]) part.members
            ]
        )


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
