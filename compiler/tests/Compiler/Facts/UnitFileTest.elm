module Compiler.Facts.UnitFileTest exposing (suite)

{-| Tests of the file of a part (`Compiler.Facts.UnitFile`).

The parts are made here: two by hand, one with no function and one in which a function has every kind of row and list and another has none, and
sixty from a rule, with numbers of every width and lists of more than 32 numbers. The blob of a row is bytes, which `==` does not look into, so parts
are compared by what they say with the blobs as numbers, and files byte by byte.

  - "smallest file": the bytes of a part with nothing in it, one by one. A change of the layout shows here.
  - "parts read back": a part that is written and read is the same part, and written again gives the same bytes.
  - "reads by position": every reader by position gives what the whole part has there, and nothing beside what the file has.
  - "three answers for a row": a function without a row of a kind has none, and a row whose bytes are damaged cannot be read, which is another answer.
  - "a word of the head changed": each of the 13 words of the head, with several values, in files whose strings are ASCII. The file is not read
    as a part, or it is the file of the part that is read (only the number of hoisted constants and the key of the unit can be changed so). Every
    reader comes to an end.
  - "cut short": the file without its last bytes, at every length, is not read as a part, and a reader by position gives what the whole file has or
    nothing.
  - "a byte changed": every byte in turn, by its lowest bit, in files whose strings are ASCII. What is read then is a part whose file these bytes
    are, unless a string of it is no ASCII: a string is not checked to be text, so bytes that are none can be read as one. With the highest bit or
    all bits of the byte changed the test is only that every reader comes to an end.
  - "a number written long": a number in more bytes than it needs is not read.
  - "random part": the first two with random contents.

-}

import Bitwise
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Facts.Parts as Parts
import Compiler.Facts.UnitFile as UnitFile
import Compiler.Monomorphize.Solver.SpecCodec exposing (Row(..))
import Expect
import Fuzz exposing (Fuzzer)
import Test exposing (Test, describe, fuzz, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.Facts.UnitFile"
        [ test "smallest file" <|
            \_ ->
                bytesOf (UnitFile.encode empty)
                    |> Expect.equal
                        (List.concat
                            [ [ 9, 0, 0, 0 ]
                            , [ 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 ]
                            , List.repeat 16 0
                            , [ 65, 0, 0, 0 ]
                            , [ 64, 0, 0, 0, 65, 0, 0, 0 ]
                            , [ 65, 0, 0, 0 ]
                            , [ 76 ]
                            , List.repeat 19 0
                            ]
                        )
        , test "parts read back" <|
            \_ -> failed (\part -> readsBack part) samples
        , test "reads by position" <|
            \_ -> failed readsByPosition samples
        , test "three answers for a row" <|
            \_ ->
                let
                    bytes : Bytes
                    bytes =
                        UnitFile.encode full

                    -- Where the directory has the place of the first row of the first function, and the place itself.
                    placeAt : Int
                    placeAt =
                        52 + 13 * List.length full.names + 76

                    place : Int
                    place =
                        wordIn bytes placeAt

                    kindsOf : Bytes -> Int -> List String
                    kindsOf file position =
                        case UnitFile.open file of
                            Nothing ->
                                [ "not opened" ]

                            Just opened ->
                                List.map (UnitFile.rowAt opened position >> answer) UnitFile.kinds
                in
                Expect.all
                    [ \_ -> kindsOf bytes 0 |> Expect.equal (List.repeat 8 "row")
                    , \_ -> kindsOf bytes 1 |> Expect.equal (List.repeat 8 "none")
                    , \_ -> kindsOf bytes 2 |> Expect.equal [ "row", "none", "none", "row", "none", "none", "none", "row" ]
                    , \_ -> kindsOf bytes 3 |> Expect.equal (List.repeat 8 "none")
                    , \_ -> kindsOf bytes 4 |> Expect.equal (List.repeat 8 "unreadable")
                    , \_ -> kindsOf (withByte place 8 bytes) 0 |> Expect.equal ("unreadable" :: List.repeat 7 "row")
                    , \_ -> kindsOf (withWord placeAt (place - 1) bytes) 0 |> Expect.equal ("unreadable" :: List.repeat 7 "row")
                    , \_ -> kindsOf (withWord placeAt 4294967295 bytes) 0 |> Expect.equal ("unreadable" :: List.repeat 7 "row")

                    -- Without its place the row is not there, and the one before it, here the lists, does not end where the next row starts.
                    , \_ -> kindsOf (withWord placeAt 0 bytes) 0 |> Expect.equal ("none" :: List.repeat 7 "row")
                    , \_ -> Maybe.andThen (\opened -> UnitFile.functionAt opened 0) (UnitFile.open (withWord placeAt 0 bytes)) |> Expect.equal Nothing
                    , \_ -> Maybe.map (always ()) (UnitFile.decode (withWord placeAt 0 bytes)) |> Expect.equal Nothing
                    ]
                    ()
        , test "a word of the head changed" <|
            \_ ->
                failed
                    (\part ->
                        let
                            bytes : Bytes
                            bytes =
                                UnitFile.encode (ascii part)

                            width : Int
                            width =
                                Bytes.width bytes
                        in
                        List.concatMap
                            (\word ->
                                let
                                    old : Int
                                    old =
                                        wordIn bytes (4 * word)
                                in
                                [ 0, 1, 7, old + 1, old - 1, old + 4, old + 13, width // 2, width, width + 1, 65536, 2147483648, 4294967295 ]
                                    |> List.filter (\value -> value >= 0 && value /= old)
                                    |> List.filterMap
                                        (\value ->
                                            let
                                                changed : Bytes
                                                changed =
                                                    withWord (4 * word) value bytes
                                            in
                                            if probe changed < 0 then
                                                Just "probe"

                                            else if not (canonical changed) then
                                                Just ("word " ++ String.fromInt word ++ " as " ++ String.fromInt value ++ " is read as another part")

                                            else if List.member word [ 0, 1, 2, 3, 4, 6, 12 ] && UnitFile.decode changed /= Nothing then
                                                Just ("word " ++ String.fromInt word ++ " as " ++ String.fromInt value ++ " is read")

                                            else
                                                Nothing
                                        )
                            )
                            (List.range 0 12)
                    )
                    (List.take 14 samples)
        , test "cut short" <|
            \_ ->
                failed
                    (\part ->
                        let
                            bytes : Bytes
                            bytes =
                                UnitFile.encode part

                            whole : List String
                            whole =
                                answers bytes
                        in
                        List.range 1 (Bytes.width bytes)
                            |> List.filter (\n -> n <= 100 || modBy 7 n == 0)
                            |> List.filterMap
                                (\n ->
                                    let
                                        short : Bytes
                                        short =
                                            cut n bytes
                                    in
                                    if UnitFile.decode short /= Nothing then
                                        Just ("without " ++ String.fromInt n ++ " bytes it is read")

                                    else if not (List.all identity (List.map2 (\was now -> now == was || now == "") whole (answers short))) then
                                        Just ("without " ++ String.fromInt n ++ " bytes a reader gives something else")

                                    else
                                        Nothing
                                )
                    )
                    (List.take 6 samples)
        , test "a byte changed" <|
            \_ ->
                failed
                    (\part ->
                        let
                            bytes : Bytes
                            bytes =
                                UnitFile.encode (ascii part)
                        in
                        List.range 0 (Bytes.width bytes - 1)
                            |> List.filterMap
                                (\at ->
                                    if not (canonical (changedAt at 1 bytes)) then
                                        Just ("with byte " ++ String.fromInt at ++ " changed another part is read")

                                    else if probe (changedAt at 255 bytes) < 0 || probe (changedAt at 128 bytes) < 0 then
                                        Just "probe"

                                    else
                                        Nothing
                                )
                    )
                    (List.take 6 samples)
        , test "a number written long" <|
            \_ ->
                let
                    -- The tail of the smallest file starts with a count of 0. Here the count is 0 in two bytes.
                    long : Bytes
                    long =
                        fromList (List.take 65 (bytesOf (UnitFile.encode empty)) ++ (128 :: 0 :: List.repeat 18 0))
                in
                Expect.all
                    [ \_ -> Maybe.map (always ()) (UnitFile.decode long) |> Expect.equal Nothing
                    , \_ -> Maybe.map (always ()) (UnitFile.open long) |> Expect.equal (Just ())
                    , \_ -> Maybe.map (always ()) (Maybe.andThen UnitFile.tailOf (UnitFile.open long)) |> Expect.equal Nothing
                    ]
                    ()
        , fuzz randomPart "random part reads back" <|
            \part -> readsBack part |> Expect.equal []
        , fuzz randomPart "random part, reads by position" <|
            \part -> readsByPosition part |> Expect.equal []
        ]


{-| Runs a check on each part and passes when none of them finds anything. The first findings are shown, each with the label of its part.
-}
failed : (Parts.Part -> List String) -> List Parts.Part -> Expect.Expectation
failed check parts =
    List.concatMap (\part -> List.map (\found -> part.label ++ ": " ++ found) (List.take 3 (check part))) parts
        |> List.take 6
        |> Expect.equal []



-- ====== THE CHECKS ======


readsBack : Parts.Part -> List String
readsBack part =
    let
        bytes : Bytes
        bytes =
            UnitFile.encode part
    in
    case UnitFile.decode bytes of
        Nothing ->
            [ "not read" ]

        Just read ->
            named
                [ ( "another part is read", plain read == plain part )
                , ( "written again it has other bytes", bytesOf (UnitFile.encode read) == bytesOf bytes )
                ]


{-| The names of those that do not hold.
-}
named : List ( String, Bool ) -> List String
named =
    List.filter (Tuple.second >> not) >> List.map Tuple.first


readsByPosition : Parts.Part -> List String
readsByPosition part =
    case UnitFile.open (UnitFile.encode part) of
        Nothing ->
            [ "not opened" ]

        Just file ->
            let
                positions : List a -> List Int
                positions xs =
                    List.range 0 (List.length xs - 1)

                specs : Int
                specs =
                    List.length part.specs

                rowsOf : Parts.SpecRows -> List (Maybe Parts.Stored)
                rowsOf spec =
                    [ spec.source, spec.inline, spec.optimize, spec.closures, spec.emit, spec.adds, spec.graph, spec.chain ]
            in
            named
                [ ( "label", UnitFile.labelOf file == Just part.label )
                , ( "unit", UnitFile.unitOf file == part.unit )
                , ( "hoisted", UnitFile.hoistedOf file == part.hoisted )
                , ( "counts", [ UnitFile.specCount file, UnitFile.nameCount file, UnitFile.stringCount file, UnitFile.typeRowCount file ] == [ specs, List.length part.names, List.length part.strings, List.length part.rows ] )
                , ( "names", List.map (UnitFile.nameAt file) (positions part.names) == List.map Just part.names )
                , ( "names outside", List.map (UnitFile.nameAt file) [ -1, List.length part.names ] == [ Nothing, Nothing ] )
                , ( "strings", List.map (UnitFile.stringAt file) (positions part.strings) == List.map Just part.strings )
                , ( "strings outside", List.map (UnitFile.stringAt file) [ -1, List.length part.strings, List.length part.strings + 1 ] == [ Nothing, Nothing, Nothing ] )
                , ( "type rows", List.map (UnitFile.typeRowAt file) (positions part.rows) == List.map Just part.rows )
                , ( "type rows outside", List.map (UnitFile.typeRowAt file) [ -1, List.length part.rows ] == [ Nothing, Nothing ] )
                , ( "symbols", List.map (UnitFile.symbolAt file) (positions part.specs) == List.map (.symbol >> Just) part.specs )
                , ( "functions"
                  , List.map (UnitFile.functionAt file) (positions part.specs)
                        == List.map (\spec -> Just { offers = spec.offers, slice = spec.slice, inlined = spec.inlined, copies = spec.copies, called = spec.called }) part.specs
                  )
                , ( "later lists"
                  , List.map (UnitFile.laterAt file) (positions part.specs)
                        == List.map (\spec -> Just { before = spec.before, final = spec.final, stamped = spec.stamped }) part.specs
                  )
                , ( "rows"
                  , List.map (\position -> List.map (UnitFile.rowAt file position >> shownRow) UnitFile.kinds) (positions part.specs)
                        == List.map (rowsOf >> List.map (Maybe.map storedBytes >> Maybe.withDefault [ -1 ])) part.specs
                  )
                , ( "functions outside"
                  , List.concatMap (\position -> [ UnitFile.symbolAt file position == Nothing, UnitFile.functionAt file position == Nothing, UnitFile.laterAt file position == Nothing, answer (UnitFile.rowAt file position UnitFile.Emit) == "unreadable" ]) [ -1, specs, specs + 1 ]
                        |> List.all identity
                  )
                , ( "tail"
                  , UnitFile.tailOf file
                        == Just { asks = part.asks, through = part.through, layouts = part.layouts, layoutsHash = part.layoutsHash, erasures = part.erasures, tested = part.tested, members = part.members }
                  )
                , ( "the whole", Maybe.map plain (UnitFile.partOf file) == Just (plain part) )
                ]


{-| What a read of a row gave: the row as numbers, `[ -1 ]` for none and `[ -2 ]` for one that cannot be read.
-}
shownRow : UnitFile.RowRead -> List Int
shownRow read =
    case read of
        UnitFile.Absent ->
            [ -1 ]

        UnitFile.Present item ->
            storedBytes item

        UnitFile.Unreadable ->
            [ -2 ]


answer : UnitFile.RowRead -> String
answer read =
    case read of
        UnitFile.Absent ->
            "none"

        UnitFile.Present _ ->
            "row"

        UnitFile.Unreadable ->
            "unreadable"


{-| Tells whether these bytes are not read as a part, or are the file of the part that is read. A part that is read with a string which is not ASCII
passes too: the files that this is asked of were written with ASCII in every string, so the bytes of such a string are not those of a string that was
written.
-}
canonical : Bytes -> Bool
canonical bytes =
    case UnitFile.decode bytes of
        Nothing ->
            True

        Just part ->
            (plain (ascii part) /= plain part) || bytesOf (UnitFile.encode part) == bytesOf bytes


{-| Runs every reader on all that the head announces, up to 300 of each kind, and returns how many reads gave something. It is there to show that the
readers come to an end.
-}
probe : Bytes -> Int
probe bytes =
    case UnitFile.open bytes of
        Nothing ->
            0

        Just file ->
            let
                upTo : Int -> List Int
                upTo count =
                    List.range 0 (min 300 count - 1)

                one : Maybe a -> Int
                one read =
                    case read of
                        Just _ ->
                            1

                        Nothing ->
                            0

                row : UnitFile.RowRead -> Int
                row read =
                    iff (answer read == "row") 1 0
            in
            List.sum
                [ one (UnitFile.labelOf file)
                , one (UnitFile.tailOf file)
                , one (UnitFile.partOf file)
                , List.sum (List.map (UnitFile.nameAt file >> one) (upTo (UnitFile.nameCount file)))
                , List.sum (List.map (UnitFile.stringAt file >> one) (upTo (UnitFile.stringCount file)))
                , List.sum (List.map (UnitFile.typeRowAt file >> one) (upTo (UnitFile.typeRowCount file)))
                , List.sum
                    (List.map
                        (\position ->
                            one (UnitFile.symbolAt file position)
                                + one (UnitFile.functionAt file position)
                                + one (UnitFile.laterAt file position)
                                + List.sum (List.map (UnitFile.rowAt file position >> row) UnitFile.kinds)
                        )
                        (upTo (UnitFile.specCount file))
                    )
                ]


{-| What every reader by position gives, as text, with an empty text where it gives nothing or cannot read. The texts of the readers come in the same
order for two files with the same head.
-}
answers : Bytes -> List String
answers bytes =
    case UnitFile.open bytes of
        Nothing ->
            []

        Just file ->
            let
                upTo : Int -> List Int
                upTo count =
                    List.range 0 (min 300 count - 1)

                text : Maybe a -> String
                text =
                    Maybe.map Debug.toString >> Maybe.withDefault ""

                rowText : UnitFile.RowRead -> String
                rowText read =
                    case read of
                        UnitFile.Present item ->
                            Debug.toString (storedBytes item)

                        UnitFile.Absent ->
                            "none"

                        UnitFile.Unreadable ->
                            ""
            in
            List.concat
                [ [ text (UnitFile.labelOf file), text (UnitFile.tailOf file), text (Maybe.map plain (UnitFile.partOf file)) ]
                , List.map (UnitFile.nameAt file >> text) (upTo (UnitFile.nameCount file))
                , List.map (UnitFile.stringAt file >> text) (upTo (UnitFile.stringCount file))
                , List.map (UnitFile.typeRowAt file >> text) (upTo (UnitFile.typeRowCount file))
                , List.concatMap
                    (\position ->
                        text (UnitFile.symbolAt file position)
                            :: text (UnitFile.functionAt file position)
                            :: text (UnitFile.laterAt file position)
                            :: List.map (UnitFile.rowAt file position >> rowText) UnitFile.kinds
                    )
                    (upTo (UnitFile.specCount file))
                ]



-- ====== BYTES ======


{-| Returns the bytes without the last `n`.
-}
cut : Int -> Bytes -> Bytes
cut n bytes =
    -- Copied, so that the bytes that were cut are not behind the end of what is returned.
    BE.encode (BE.bytes (BD.decode (BD.bytes (Bytes.width bytes - n)) bytes |> Maybe.withDefault bytes))


bytesOf : Bytes -> List Int
bytesOf bytes =
    BD.decode
        (BD.loop ( Bytes.width bytes, [] )
            (\( left, acc ) ->
                if left <= 0 then
                    BD.succeed (BD.Done (List.reverse acc))

                else
                    BD.map (\byte -> BD.Loop ( left - 1, byte :: acc )) BD.unsignedInt8
            )
        )
        bytes
        |> Maybe.withDefault []


fromList : List Int -> Bytes
fromList =
    List.map BE.unsignedInt8 >> BE.sequence >> BE.encode


{-| The bytes with the byte at `at` changed in the bits of `mask`.
-}
changedAt : Int -> Int -> Bytes -> Bytes
changedAt at mask bytes =
    case BD.decode (BD.map3 (\before byte after -> ( before, byte, after )) (BD.bytes at) BD.unsignedInt8 (BD.bytes (Bytes.width bytes - at - 1))) bytes of
        Just ( before, byte, after ) ->
            BE.encode (BE.sequence [ BE.bytes before, BE.unsignedInt8 (Bitwise.xor mask byte), BE.bytes after ])

        Nothing ->
            bytes


wordIn : Bytes -> Int -> Int
wordIn bytes at =
    BD.decode (BD.bytes at |> BD.andThen (\_ -> BD.unsignedInt32 Bytes.LE)) bytes |> Maybe.withDefault -1


{-| The bytes with another number of 32 bits at `at`.
-}
withWord : Int -> Int -> Bytes -> Bytes
withWord at value bytes =
    case BD.decode (BD.map2 Tuple.pair (BD.bytes at) (BD.bytes 4 |> BD.andThen (\_ -> BD.bytes (Bytes.width bytes - at - 4)))) bytes of
        Just ( before, after ) ->
            BE.encode (BE.sequence [ BE.bytes before, BE.unsignedInt32 Bytes.LE value, BE.bytes after ])

        Nothing ->
            bytes


withByte : Int -> Int -> Bytes -> Bytes
withByte at value bytes =
    fromList (List.indexedMap (\i byte -> iff (i == at) value byte) (bytesOf bytes))


iff : Bool -> a -> a -> a
iff condition yes no =
    if condition then
        yes

    else
        no


{-| What an item says, with its blob as numbers.
-}
storedBytes : Parts.Stored -> List Int
storedBytes item =
    List.concat [ [ List.length item.rows ], item.rows, [ List.length item.strings ], item.strings, [ List.length item.specs ], item.specs, [ List.length item.lambdas ], item.lambdas, [ item.vars ], bytesOf item.blob ]


{-| What a part says, with the blobs of its rows as numbers.
-}
plain : Parts.Part -> ( ( List String, List Row, List Parts.Name ), List ( ( String, Parts.Offers ), List (List Int), List (List Int) ), ( List Parts.Ask, List (List Int), ( Parts.Name, List ( Int, Int ) ) ) )
plain part =
    ( ( part.label :: part.unit :: String.fromInt part.hoisted :: part.strings, part.rows, part.names )
    , List.map
        (\spec ->
            ( ( spec.symbol ++ " " ++ spec.slice, spec.offers )
            , List.map (Maybe.map storedBytes >> Maybe.withDefault [ -1 ]) [ spec.source, spec.inline, spec.optimize, spec.closures, spec.emit, spec.adds, spec.graph, spec.chain ]
            , [ spec.before, spec.inlined, spec.final, spec.stamped, spec.copies, spec.called ]
            )
        )
        part.specs
    , ( part.asks, [ part.through, part.layouts, part.erasures, part.tested ], ( part.layoutsHash, part.members ) )
    )



-- ====== PARTS ======


samples : List Parts.Part
samples =
    empty :: full :: List.map ruled (List.range 1 60)


{-| The part with only ASCII in its strings.
-}
ascii : Parts.Part -> Parts.Part
ascii part =
    let
        plainText : String -> String
        plainText =
            String.filter (\c -> Char.toCode c < 128)
    in
    { part
        | label = plainText part.label
        , strings = List.map plainText part.strings
        , specs = List.map (\spec -> { spec | symbol = plainText spec.symbol }) part.specs
        , asks = List.map (\ask -> { ask | part = plainText ask.part }) part.asks
    }


{-| A part with nothing in it.
-}
empty : Parts.Part
empty =
    { label = "L"
    , unit = ""
    , hoisted = 0
    , strings = []
    , rows = []
    , names = []
    , specs = []
    , asks = []
    , through = []
    , layouts = []
    , layoutsHash = ( 0, 0 )
    , erasures = []
    , tested = []
    , members = []
    }


blob : List Int -> Bytes
blob =
    fromList


{-| A part with four functions. The first has every row and every list, the second none of them, the third some, and the last has no row, so its
area ends with its lists, where the tail starts.
-}
full : Parts.Part
full =
    let
        nothing : Parts.SpecRows
        nothing =
            { symbol = "Main_g_$_2"
            , source = Nothing
            , inline = Nothing
            , optimize = Nothing
            , closures = Nothing
            , emit = Nothing
            , adds = Nothing
            , graph = Nothing
            , chain = Nothing
            , offers = { source = ( 0, 0 ), inline = ( 0, 0 ), optimize = ( 0, 0 ), emit = ( 0, 0 ) }
            , slice = ""
            , before = []
            , inlined = []
            , final = []
            , stamped = []
            , copies = []
            , called = []
            }

        item : Int -> Parts.Stored
        item n =
            { rows = List.range 0 (modBy 3 n)
            , strings = iff (modBy 2 n == 0) [ 1, 0 ] []
            , specs = [ n, 300 * n ]
            , lambdas = iff (modBy 3 n == 0) [ 2 ] []
            , vars = iff (n > 4) (n - 4) 0
            , blob = blob (List.range 1 (17 * n))
            }
    in
    { label = "author/project:Main#0"
    , unit = "0123456789abcdef89abcdef01234567"
    , hoisted = 2
    , strings = [ "first", "", "Main_f_$_1$lambda", "with ü and ý", String.repeat 70 "long" ]
    , rows = [ Row 3 [] [] [], Row 12 [ 0, 1, 70000 ] [ 0, 4 ] [ 0 ], Row 28 [ 67108863, 4294967295 ] [] [ 0, 1 ], Row 300 (List.range 100 140) [ 2 ] [ 2, 1, 0 ] ]
    , names = [ Parts.nameOf "Main_f_$_1", Parts.nameOf "Main_g_$_2", Parts.nameOf "Main_h_$_3", Parts.nameOf "Main_i_$_4", ( 4503599627370495, 4503599627370495 ), ( 4294967296, 1 ) ]
    , specs =
        [ { symbol = "Main_f_$_1"
          , source = Just (item 1)
          , inline = Just (item 2)
          , optimize = Just (item 3)
          , closures = Just (item 4)
          , emit = Just (item 5)
          , adds = Just (item 6)
          , graph = Just (item 7)
          , chain = Just (item 8)
          , offers = { source = ( 1, 2 ), inline = ( 4503599627370495, 0 ), optimize = ( 0, 4503599627370495 ), emit = ( 1234567890123456, 4294967296 ) }
          , slice = "ffffffffffffffffffffffffffffffff"
          , before = [ 1, 4 ]
          , inlined = [ 4 ]
          , final = [ 1, 2, 5 ]
          , stamped = [ 3 ]
          , copies = List.range 0 39
          , called = [ 5, 5 ]
          }
        , nothing
        , { nothing | symbol = "Main_h_$_3", source = Just (item 0), closures = Just (item 9), chain = Just (item 6), slice = "00000000000000000000000000000000", final = [ 0 ] }
        , { nothing | symbol = "Main_i_$_4", stamped = [ 300000000 ] }
        ]
    , asks = [ { part = "author/project:Other#1", names = [ 4, 5 ], values = ( 77, 78 ) }, { part = "", names = [], values = ( 0, 0 ) } ]
    , through = [ 5 ]
    , layouts = [ 1, 3 ]
    , layoutsHash = ( 1234567890123456, 4503599627370495 )
    , erasures = [ 0, 1, 2, 3 ]
    , tested = [ 2 ]
    , members = [ ( 2, 0 ), ( 3, 4 ) ]
    }


{-| A number that follows from another one, below 2^31.
-}
mixed : Int -> Int
mixed n =
    let
        step : Int -> Int
        step x =
            modBy 2147483647 (48271 * x)
    in
    step (step (step (modBy 2147483647 (n + 1) + 1)))


{-| A number of some width, one for each key.
-}
number : Int -> Int
number key =
    case modBy 6 (mixed key) of
        0 ->
            modBy 128 (mixed (key + 1))

        1 ->
            128 + modBy 16000 (mixed (key + 1))

        2 ->
            16384 + modBy 2000000 (mixed (key + 1))

        3 ->
            2097152 + modBy 200000000 (mixed (key + 1))

        4 ->
            268435456 + mixed (key + 1)

        _ ->
            modBy 4 (mixed (key + 1))


{-| A list of none, one, a few or more than 32 of something, one for each key.
-}
several : Int -> (Int -> a) -> List a
several key item =
    let
        count : Int
        count =
            case modBy 9 (mixed key) of
                0 ->
                    1

                1 ->
                    2

                2 ->
                    5

                3 ->
                    33 + modBy 20 (mixed (key + 7))

                _ ->
                    0
    in
    List.map (\i -> item (mixed (31 * key + i))) (List.range 1 count)


words : Int -> String
words key =
    case modBy 5 (mixed key) of
        0 ->
            ""

        1 ->
            "x"

        2 ->
            "Main_f_$_" ++ String.fromInt key

        3 ->
            "ü" ++ String.repeat (modBy 90 (mixed (key + 3))) "ab"

        _ ->
            "author/project:Main"


hashes : Int -> String
hashes key =
    case modBy 4 (mixed key) of
        0 ->
            ""

        1 ->
            "00000000000000000000000000000000"

        2 ->
            "ffffffffffffffffffffffffffffffff"

        _ ->
            "0123456789abcdef89abcdef01234567"


lanes : Int -> Parts.Name
lanes key =
    let
        lane : Int -> Int
        lane k =
            case modBy 5 (mixed k) of
                0 ->
                    0

                1 ->
                    4294967295

                2 ->
                    4294967296

                3 ->
                    4503599627370495

                _ ->
                    mixed (k + 1) * 2097152 + modBy 2097152 (mixed (k + 2))
    in
    ( lane key, lane (key + 50) )


{-| A part that follows from a number.
-}
ruled : Int -> Parts.Part
ruled n =
    let
        key : Int
        key =
            100000 * n

        maybeItem : Int -> Maybe Parts.Stored
        maybeItem k =
            if modBy 3 (mixed k) == 0 then
                Nothing

            else
                Just
                    { rows = several (k + 1) number
                    , strings = several (k + 2) number
                    , specs = several (k + 3) number
                    , lambdas = several (k + 4) number
                    , vars = modBy 3 (mixed (k + 5))
                    , blob = blob (List.map (mixed >> modBy 256) (List.range 1 (iff (modBy 7 (mixed (k + 6)) == 0) 300 (modBy 20 (mixed (k + 7))))))
                    }

        spec : Int -> Parts.SpecRows
        spec k =
            { symbol = words (k + 1)
            , source = maybeItem (k + 10)
            , inline = maybeItem (k + 20)
            , optimize = maybeItem (k + 30)
            , closures = maybeItem (k + 40)
            , emit = maybeItem (k + 50)
            , adds = maybeItem (k + 60)
            , graph = maybeItem (k + 70)
            , chain = maybeItem (k + 80)
            , offers = { source = lanes (k + 2), inline = lanes (k + 3), optimize = lanes (k + 4), emit = lanes (k + 5) }
            , slice = hashes (k + 6)
            , before = several (k + 90) number
            , inlined = several (k + 91) number
            , final = several (k + 92) number
            , stamped = several (k + 93) number
            , copies = several (k + 94) number
            , called = several (k + 95) number
            }

        specs : List Parts.SpecRows
        specs =
            List.map (\i -> spec (key + 1000 * i)) (List.range 1 (modBy 5 (mixed key)))

        -- A row names only rows before it.
        rows : List Row
        rows =
            List.indexedMap
                (\i k ->
                    Row (number k)
                        (several (k + 1) number)
                        (several (k + 2) number)
                        (if i == 0 then
                            []

                         else
                            several (k + 3) (mixed >> modBy i)
                        )
                )
                (several (key + 1) identity)
    in
    { label = "part " ++ String.fromInt n ++ words (key + 2)
    , unit = hashes (key + 3)
    , hoisted = number (key + 4)
    , strings = several (key + 5) words
    , rows = rows
    , names = List.map (\i -> lanes (key + 500 + i)) (List.range 1 (List.length specs)) ++ several (key + 6) lanes
    , specs = specs
    , asks = several (key + 7) (\k -> { part = words k, names = several (k + 1) number, values = lanes (k + 2) })
    , through = several (key + 8) number
    , layouts = several (key + 9) number
    , layoutsHash = lanes (key + 10)
    , erasures = several (key + 11) number
    , tested = several (key + 12) number
    , members = several (key + 13) (\k -> ( number k, number (k + 1) ))
    }



-- ====== RANDOM PARTS ======


{-| A part that follows from a random number.
-}
randomPart : Fuzzer Parts.Part
randomPart =
    Fuzz.map ruled (Fuzz.intRange 61 20000)
