module StringSearch exposing
    ( Form(..)
    , benchAffix
    , benchContains
    , benchHtmlScan
    , benchIndexes
    , benchRopeTinyLeaves
    , benchSplit
    , chunkTail
    , decodeAscii
    , fillerBase
    , forceUtf16
    , text
    )

{-| Times String searching, mostly on a text of about a million UTF-16 units held in different ways.
How fast `contains`, `indexes`, `split`, `startsWith` and `endsWith` can be depends on how the
runtime keeps the String they read. `Form` names the three ways that eco's native and JVM runtimes
have and that are timed here.

The text is a number of _chunks_. A chunk is _filler_, which has only the letters `a` to `h`, and
then the 16 units of `chunkTail`, which hold the chunk's number and, in every seventh chunk, a tag.
The strings searched for, the _needles_, each contain a character that the filler lacks, so the
expected positions, lengths and answers follow from how the text is built. No needle given to
`indexes` can overlap itself, so it does not matter whether `indexes` resumes after a match or one
unit later.

Four workloads take a `Form` and a number of rounds, and work on 256 chunks of 4,096 units:

  - `benchContains`: a needle found in chunk 1, one found in the last chunk, and two that are
    absent.
  - `benchIndexes`: four needles of 1 to 8 units. The longest, `</b>abcd`, begins in one chunk and
    ends in the next.
  - `benchSplit`: a split on `|`, checked by the lengths of the parts.
  - `benchAffix`: `startsWith` and `endsWith`, with short and long affixes that match and that do
    not.

Two workloads take only a number of rounds, and build a text of their own:

  - `benchRopeTinyLeaves`: `indexes` and `contains` on a text appended from 16,384 chunks of 64
    units.
  - `benchHtmlScan`: a page of HTML-like elements, searched as a hand-written parser might. It finds
    tags with `indexes`, splits the page on `<`, and tests the parts with `startsWith`.

-}

import Bytes.Decode
import Bytes.Encode


{-| The way a haystack, the String that is searched, is made, and so how eco's native and JVM
runtimes keep it.

`Flat` is one contiguous run of UTF-16 units. The text gets an `é` at its end, which keeps it from
being stored as ASCII.

`Utf8` is the text decoded from Bytes. It is all ASCII, and is kept at one byte per character.

`Rope` is the text as `++` built it, one chunk at a time. At this length it is a rope, a tree whose
leaves are shorter Strings.

-}
type Form
    = Flat
    | Utf8
    | Rope


{-| 4,096 units of `abcdefgh` repeated, the text that the filler of a chunk is cut from.
-}
fillerBase : String
fillerBase =
    String.concat (List.repeat 512 "abcdefgh")


{-| Returns the last 16 units of chunk `i`: `|`, `i` in six digits, `|`, and then `<b>x</b>` if the
chunk has a tag and `ooooooo.` if not. The length holds for `i` from 0 to 999,999.
-}
chunkTail : Int -> String
chunkTail i =
    "|"
        ++ String.padLeft 6 '0' (String.fromInt i)
        ++ "|"
        ++ (if hasTag i then
                "<b>x</b>"

            else
                "ooooooo."
           )


{-| Returns whether chunk `i` has a tag, which one chunk in seven does.
-}
hasTag : Int -> Bool
hasTag i =
    modBy 7 i == 3


{-| Returns the text of `count` chunks of `n` units, built by appending one chunk at a time.

`n` must be from 16 to 4,112, because a chunk is its 16-unit tail and at most the whole of
`fillerBase`.

-}
text : Int -> Int -> String
text n count =
    List.foldl (\i acc -> acc ++ String.left (n - 16) fillerBase ++ chunkTail i) "" (List.range 0 (count - 1))


{-| Returns `s` followed by `é`, as one contiguous UTF-16 String in eco's native and JVM runtimes:
`String.map` copies it, and the `é` keeps the copy from being ASCII. A NUL character in `s` becomes
a space.
-}
forceUtf16 : String -> String
forceUtf16 s =
    String.map
        (\c ->
            if c == '\u{0000}' then
                ' '

            else
                c
        )
        (s ++ "é")


{-| Returns the ASCII String `s` encoded to Bytes and decoded back, so that eco's native and JVM
runtimes keep it at one byte per character.
-}
decodeAscii : String -> String
decodeAscii s =
    let
        bytes =
            Bytes.Encode.encode (Bytes.Encode.string s)
    in
    Bytes.Decode.decode (Bytes.Decode.string (Bytes.Encode.getStringWidth s)) bytes
        |> Maybe.withDefault ""


{-| Returns the text of `count` chunks of `n` units in the given form, paired with what follows the
last chunk in it: `é` for `Flat`, and nothing for the others.
-}
haystack : Form -> Int -> Int -> ( String, String )
haystack form n count =
    let
        t =
            text n count
    in
    case form of
        Flat ->
            ( forceUtf16 t, "é" )

        Utf8 ->
            ( decodeAscii t, "" )

        Rope ->
            ( t, "" )


{-| Runs `round` `rounds` times and returns the number of rounds that gave `True`.
-}
countRounds : Int -> (() -> Bool) -> Int
countRounds rounds round =
    List.foldl
        (\_ c ->
            if round () then
                c + 1

            else
                c
        )
        0
        (List.range 1 rounds)


{-| The number of chunks in the haystack of the workloads that take a `Form`.
-}
chunks : Int
chunks =
    256


{-| The length in UTF-16 units of a chunk in the workloads that take a `Form`.
-}
chunkLen : Int
chunkLen =
    4096


{-| Searches the haystack with `String.contains`, `rounds` times over, for two needles that are
there and two that are not. Checks the four answers of each round.
-}
benchContains : Form -> Int -> Bool
benchContains form rounds =
    let
        ( hay, _ ) =
            haystack form chunkLen chunks

        needles =
            [ "|000001|"
            , "|" ++ String.padLeft 6 '0' (String.fromInt (chunks - 1)) ++ "|"
            , "|999999|"
            , String.left 16 fillerBase ++ "Z"
            ]
    in
    countRounds rounds (\() -> List.map (\nd -> String.contains nd hay) needles == [ True, True, False, False ])
        == rounds


{-| Returns the positions of `|`, `<b>`, `o.` and `</b>abcd`, in that order, in the text of `count`
chunks of `n` units. They are computed from `n` and `count` without searching. `n` must be at least
20, so that the filler has the `abcd` of the last needle.
-}
expectedIndexes : Int -> Int -> List (List Int)
expectedIndexes n count =
    let
        is =
            List.range 0 (count - 1)

        tailAt i =
            i * n + n - 16
    in
    [ List.concatMap (\i -> [ tailAt i, tailAt i + 7 ]) is
    , List.filterMap
        (\i ->
            if hasTag i then
                Just (tailAt i + 8)

            else
                Nothing
        )
        is
    , List.filterMap
        (\i ->
            if hasTag i then
                Nothing

            else
                Just (tailAt i + 14)
        )
        is
    , List.filterMap
        (\i ->
            if hasTag i && i < count - 1 then
                Just (tailAt i + 12)

            else
                Nothing
        )
        is
    ]


{-| The needles whose positions `expectedIndexes` gives, in the same order.
-}
indexNeedles : List String
indexNeedles =
    [ "|", "<b>", "o.", "</b>abcd" ]


{-| Finds the positions of `indexNeedles` in the haystack with `String.indexes`, `rounds` times
over, and checks them against `expectedIndexes`.
-}
benchIndexes : Form -> Int -> Bool
benchIndexes form rounds =
    let
        ( hay, _ ) =
            haystack form chunkLen chunks

        expected =
            expectedIndexes chunkLen chunks
    in
    countRounds rounds (\() -> List.map (\nd -> String.indexes nd hay) indexNeedles == expected) == rounds


{-| Splits the haystack on `|`, `rounds` times over. Checks the number of parts and their lengths,
not their text.
-}
benchSplit : Form -> Int -> Bool
benchSplit form rounds =
    let
        ( hay, extra ) =
            haystack form chunkLen chunks

        expected =
            (chunkLen - 16)
                :: List.concatMap (\_ -> [ 6, 8 + chunkLen - 16 ]) (List.range 1 (chunks - 1))
                ++ [ 6, 8 + String.length extra ]
    in
    countRounds rounds (\() -> List.map String.length (String.split "|" hay) == expected) == rounds


{-| Tests the haystack with `String.startsWith` and `String.endsWith`, `rounds` times over, and
checks the eight answers of each round.

The affixes have 16 and 1,024 units, except that the short suffix for `Flat` has 17, because it
includes the `é`. Those that do not match differ in one unit, the last of a prefix and the first of
a suffix.

-}
benchAffix : Form -> Int -> Bool
benchAffix form rounds =
    let
        ( hay, extra ) =
            haystack form chunkLen chunks

        lastTail =
            chunkTail (chunks - 1) ++ extra

        lastFiller =
            String.left (chunkLen - 16) fillerBase

        suffixOf len =
            String.right (len - String.length lastTail) lastFiller ++ lastTail

        spoilFirst s =
            "Z" ++ String.dropLeft 1 s

        spoilLast s =
            String.dropRight 1 s ++ "Z"

        prefixes =
            [ String.left 16 fillerBase, String.left 1024 fillerBase ]

        suffixes =
            [ suffixOf 16, suffixOf 1024 ]

        round () =
            List.map (\p -> String.startsWith p hay) (prefixes ++ List.map spoilLast prefixes)
                ++ List.map (\s -> String.endsWith s hay) (suffixes ++ List.map spoilFirst suffixes)
                == [ True, True, False, False, True, True, False, False ]
    in
    countRounds rounds round == rounds


{-| Searches a text appended from many short chunks with `String.indexes` for three needles and with
`String.contains` for one, `rounds` times over. Checks the positions and the answer.

The needle of `contains` is in chunk 1, so most of the reading is done by `indexes`. In eco's native
runtime `++` joins short parts at the end of a rope into a larger leaf, so a leaf there holds
several chunks.

-}
benchRopeTinyLeaves : Int -> Bool
benchRopeTinyLeaves rounds =
    let
        n =
            64

        count =
            16384

        hay =
            text n count

        expected =
            List.drop 1 (expectedIndexes n count)

        round () =
            List.map (\nd -> String.indexes nd hay) (List.drop 1 indexNeedles)
                == expected
                && String.contains "|000001|" hay
    in
    countRounds rounds round == rounds



-- HTML


{-| The number of elements in the page that `benchHtmlScan` searches.
-}
elements : Int
elements =
    8000


{-| Returns element `k` of the page: a `div` of class `c0` to `c9` holding a bold word of 3 to 7
letters, and a line break.
-}
element : Int -> String
element k =
    "<div class=\"c"
        ++ String.fromInt (modBy 10 k)
        ++ "\"><b>"
        ++ String.left (3 + modBy 5 k) "abcdefgh"
        ++ "</b></div>\n"


{-| Searches a page of `elements` elements, `rounds` times over. Checks the number of `<div` found
by `String.indexes`, the number of parts from splitting on `<`, how many parts start as a bold word
and as a `div` of class `c7` do, and the answers of `String.contains` for a class that is there and
one that is not.
-}
benchHtmlScan : Int -> Bool
benchHtmlScan rounds =
    let
        body =
            List.foldl (\k acc -> acc ++ element k) "" (List.range 0 (elements - 1))

        page =
            String.concat [ "<!doctype html>\n", body, "\n" ]

        sevens =
            List.length (List.filter (\k -> modBy 10 k == 7) (List.range 0 (elements - 1)))

        round () =
            let
                parts =
                    String.split "<" page
            in
            (List.length (String.indexes "<div" page) == elements)
                && (List.length parts == 4 * elements + 2)
                && (List.length (List.filter (String.startsWith "b>") parts) == elements)
                && (List.length (List.filter (String.startsWith "div class=\"c7\"") parts) == sevens)
                && String.contains "class=\"c7\"" page
                && not (String.contains "class=\"c10\"" page)
    in
    countRounds rounds round == rounds
