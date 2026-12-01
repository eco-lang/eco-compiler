module UnconsFusionTest exposing (main)

{-| `case String.uncons s of` at the sites eco compiles without building the `Maybe` and the tuple
(plans/string-search-split-uncons.md F3b, `EcoUnconsFusion`), and at sites where the `Maybe` is used
as a value, which keep the kernel call. Both must agree with elm/core's, recorded from the
JavaScript backend.

The text mixes ASCII, `é` and U+1F600 (a surrogate pair, one `Char`), and the walks run on a flat
String, a slice of one (`String.dropLeft`), a String built by `++` past the rope threshold, and the
empty String. Characters are logged as decimal codes.

-}

-- CHECK: walk flat: "(9,129502)"
-- CHECK: walk slice: "(7,129172)"
-- CHECK: walk rope: "(40000,2100000)"
-- CHECK: walk empty: "(0,0)"
-- CHECK: nothing first: "[97,233,128512,98]"
-- CHECK: char only: "97"
-- CHECK: rest only: "4"
-- CHECK: literal pattern: "(True,False)"
-- CHECK: as value: "[Just (97,4),Nothing]"
-- CHECK: maybe map: "Just 97"
-- CHECK: alias: "Just 97"

import ConformanceHelp exposing (logAll, worker)


text : String
text =
    "aé" ++ String.fromChar (Char.fromCode 0x0001F600) ++ "bcd" ++ "xyz"


{-| The number of `Char`s in `s` and the sum of their codes, read by `uncons` one at a time: the
shape that is fused.
-}
walk : String -> ( Int, Int ) -> ( Int, Int )
walk s ( n, sum ) =
    case String.uncons s of
        Just ( c, rest ) ->
            walk rest ( n + 1, sum + Char.toCode c )

        Nothing ->
            ( n, sum )


{-| The codes of `s`, with the `Nothing` branch first.
-}
codes : String -> List Int
codes s =
    case String.uncons s of
        Nothing ->
            []

        Just ( c, rest ) ->
            Char.toCode c :: codes rest


charOnly : String -> Int
charOnly s =
    case String.uncons s of
        Just ( c, _ ) ->
            Char.toCode c

        Nothing ->
            -1


restOnly : String -> Int
restOnly s =
    case String.uncons s of
        Just ( _, rest ) ->
            String.length rest

        Nothing ->
            -1


startsWithA : String -> Bool
startsWithA s =
    case String.uncons s of
        Just ( 'a', _ ) ->
            True

        _ ->
            False


{-| The `Maybe` kept as a value: not fused.
-}
asValue : List String -> List (Maybe ( Int, Int ))
asValue =
    List.map (String.uncons >> Maybe.map (\( c, rest ) -> ( Char.toCode c, String.length rest )))


showPair : ( Int, Int ) -> String
showPair ( a, b ) =
    "(" ++ String.fromInt a ++ "," ++ String.fromInt b ++ ")"


showMaybe : Maybe ( Int, Int ) -> String
showMaybe m =
    case m of
        Just p ->
            "Just " ++ showPair p

        Nothing ->
            "Nothing"


report : ()
report =
    let
        flat =
            String.map identity text

        rope =
            List.foldl (\i acc -> acc ++ String.fromInt (modBy 10 i)) "" (List.range 1 40000)

        aliasResult =
            case String.uncons text of
                (Just ( c, _ )) as m ->
                    Maybe.map (\_ -> Char.toCode c) m

                Nothing ->
                    Nothing
    in
    logAll
        [ ( "walk flat", showPair (walk flat ( 0, 0 )) )
        , ( "walk slice", showPair (walk (String.dropLeft 2 flat) ( 0, 0 )) )
        , ( "walk rope", showPair (walk (String.map identity "" ++ rope) ( 0, 0 )) )
        , ( "walk empty", showPair (walk "" ( 0, 0 )) )
        , ( "nothing first", "[" ++ String.join "," (List.map String.fromInt (List.take 4 (codes text))) ++ "]" )
        , ( "char only", String.fromInt (charOnly text) )
        , ( "rest only", String.fromInt (restOnly "abcde") )
        , ( "literal pattern", "(" ++ boolStr (startsWithA text) ++ "," ++ boolStr (startsWithA "ba") ++ ")" )
        , ( "as value", "[" ++ String.join "," (List.map showMaybe (asValue [ "abcde", "" ])) ++ "]" )
        , ( "maybe map", maybeInt (Maybe.map (Tuple.first >> Char.toCode) (String.uncons text)) )
        , ( "alias", maybeInt aliasResult )
        ]


boolStr : Bool -> String
boolStr b =
    if b then
        "True"

    else
        "False"


maybeInt : Maybe Int -> String
maybeInt m =
    case m of
        Just i ->
            "Just " ++ String.fromInt i

        Nothing ->
            "Nothing"


main : Program () () ()
main =
    worker report
