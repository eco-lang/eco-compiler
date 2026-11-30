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

{-| The String search operations, `contains`, `indexes`, `split`, `startsWith` and `endsWith`, on a
haystack of about a million units in each of the forms eco's runtime keeps a String in
(plans/string-rope-search-in-place.md, W0). Each operation runs `size` rounds on one haystack:

  - `Flat`: one contiguous UTF-16 String. It is made with `String.map` and ends in `é`, so the
    runtime cannot keep it as UTF-8.
  - `Utf8`: the ASCII text decoded from Bytes with `Bytes.Decode.string`, which eco keeps as UTF-8
    without widening it.
  - `Rope`: the text built by appending 4,096-unit chunks with `++`, which eco keeps as a rope (a
    tree of the chunks) once it is longer than 128 Ki units.

The official compiler's JavaScript keeps every one of them as a JavaScript string, so there the
three forms cost about the same.

The text is `count` chunks. Chunk `i` is `n - 16` units of `fillerBase` (letters `a` to `h` only),
then `chunkTail i`: `|`, `i` in six digits, `|`, and `<b>x</b>` when `i` is 3 more than a multiple
of 7, `ooooooo.` otherwise. Every needle contains a character the filler lacks, so the generator
knows every match: the checks compare each result with positions, lengths and answers computed from
the generator alone. No needle can overlap itself, so the checks hold whether `indexes` resumes
after a match (as elm/core does) or one unit later.

  - `benchContains`: a needle found in chunk 1, one found in the last chunk, and two absent (one of
    them 17 units long).
  - `benchIndexes`: `|` (1 unit), `<b>` (3 units), `o.` (2 units) and `</b>abcd` (8 units), which
    spans the end of one chunk and the start of the next, so in a rope it spans two leaves.
  - `benchSplit`: split on `|`, checked by the parts' lengths.
  - `benchAffix`: `startsWith` and `endsWith` with 16- and 1,024-unit affixes, matching and not.
  - `benchRopeTinyLeaves`: `indexes` and `contains` on a rope of 16,384 chunks of 64 units, so that
    matches span leaves all over the tree. Appending one chunk at a time makes the rope about 16,000
    nodes deep, and before plans/string-rope-search-in-place.md `contains` read a rope one `charAt`
    at a time, each walking down from the root: so the `contains` needle is one found early (in chunk
    1), since an absent one would take hours.
  - `benchHtmlScan`: a page of HTML-like elements built with `++` and `String.concat`, searched as
    a hand-written parser does: tags by `indexes`, the text split on `<`, and the parts tested with
    `startsWith` and `contains`.

-}

import Bytes.Decode
import Bytes.Encode


{-| The form a haystack is kept in; see the module documentation.
-}
type Form
    = Flat
    | Utf8
    | Rope


{-| 4,096 units of `abcdefgh` repeated: the filler every chunk starts with.
-}
fillerBase : String
fillerBase =
    String.concat (List.repeat 512 "abcdefgh")


{-| The last 16 units of chunk `i`.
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


hasTag : Int -> Bool
hasTag i =
    modBy 7 i == 3


{-| The text of `count` chunks of `n` units, built by appending one chunk at a time.
-}
text : Int -> Int -> String
text n count =
    List.foldl (\i acc -> acc ++ String.left (n - 16) fillerBase ++ chunkTail i) "" (List.range 0 (count - 1))


{-| `s` followed by `é`, as one contiguous UTF-16 String: `String.map` copies it, and the `é`
keeps the copy out of UTF-8.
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


{-| The ASCII String `s`, encoded to Bytes and decoded back, so that eco keeps it as UTF-8.
-}
decodeAscii : String -> String
decodeAscii s =
    let
        bytes =
            Bytes.Encode.encode (Bytes.Encode.string s)
    in
    Bytes.Decode.decode (Bytes.Decode.string (Bytes.Encode.getStringWidth s)) bytes
        |> Maybe.withDefault ""


{-| The haystack of `count` chunks of `n` units in `form`, and what follows the last chunk in it
(`é` for `Flat`).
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


{-| Runs `round` `rounds` times and counts the rounds that give `True`.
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


chunks : Int
chunks =
    256


chunkLen : Int
chunkLen =
    4096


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


{-| The positions of `|`, `<b>`, `o.` and `</b>abcd` in the text of `count` chunks of `n` units.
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


indexNeedles : List String
indexNeedles =
    [ "|", "<b>", "o.", "</b>abcd" ]


benchIndexes : Form -> Int -> Bool
benchIndexes form rounds =
    let
        ( hay, _ ) =
            haystack form chunkLen chunks

        expected =
            expectedIndexes chunkLen chunks
    in
    countRounds rounds (\() -> List.map (\nd -> String.indexes nd hay) indexNeedles == expected) == rounds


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


elements : Int
elements =
    8000


{-| Element `k` of the page: a `div` of class `c0` to `c9` holding a bold word of 3 to 7 letters.
-}
element : Int -> String
element k =
    "<div class=\"c"
        ++ String.fromInt (modBy 10 k)
        ++ "\"><b>"
        ++ String.left (3 + modBy 5 k) "abcdefgh"
        ++ "</b></div>\n"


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
