module UnconsFusionTest exposing (main)

{-| eco compiles `case String.uncons s of` without building the `Maybe` and the tuple where the code
only takes them apart again. Where the `Maybe` is used as a value, the kernel call stays. Both ways
must give what elm/core gives, which is the expected output here.

The four `walk` lines take a String apart to its end: a flat String, what `String.dropLeft` leaves
of it, a rope (a String that eco keeps as a tree of its pieces, here one built by 40,000 appends)
and the empty String. `nothing first`, `char only`, `rest only` and `literal pattern` are other
shapes of the `case`. `as value`, `maybe map` and `alias` use the `Maybe` itself.

The text mixes ASCII, `é` and U+1F600 (a surrogate pair, one `Char`). Characters are logged as
decimal codes.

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


{-| Nine `Char`s in ten units. The third is U+1F600.
-}
text : String
text =
    "aé" ++ String.fromChar (Char.fromCode 0x0001F600) ++ "bcd" ++ "xyz"


{-| Returns the number of `Char`s in `s` and the sum of their codes, read by `uncons` one at a time
and added to the pair given: the shape that is fused.
-}
walk : String -> ( Int, Int ) -> ( Int, Int )
walk s ( n, sum ) =
    case String.uncons s of
        Just ( c, rest ) ->
            walk rest ( n + 1, sum + Char.toCode c )

        Nothing ->
            ( n, sum )


{-| Returns the codes of `s`. The `Nothing` branch comes first.
-}
codes : String -> List Int
codes s =
    case String.uncons s of
        Nothing ->
            []

        Just ( c, rest ) ->
            Char.toCode c :: codes rest


{-| Returns the code of the first `Char`, or -1. The rest is not used.
-}
charOnly : String -> Int
charOnly s =
    case String.uncons s of
        Just ( c, _ ) ->
            Char.toCode c

        Nothing ->
            -1


{-| Returns the length of the rest after the first `Char`, or -1. The `Char` is not used.
-}
restOnly : String -> Int
restOnly s =
    case String.uncons s of
        Just ( _, rest ) ->
            String.length rest

        Nothing ->
            -1


{-| Returns whether `s` starts with `a`, by a literal pattern inside the `Just`.
-}
startsWithA : String -> Bool
startsWithA s =
    case String.uncons s of
        Just ( 'a', _ ) ->
            True

        _ ->
            False


{-| Returns the first code and the length of the rest of each String. The `Maybe` is kept as a
value, so the `uncons` is not fused.
-}
asValue : List String -> List (Maybe ( Int, Int ))
asValue =
    List.map (String.uncons >> Maybe.map (\( c, rest ) -> ( Char.toCode c, String.length rest )))


{-| Returns the pair as text, without spaces.
-}
showPair : ( Int, Int ) -> String
showPair ( a, b ) =
    "(" ++ String.fromInt a ++ "," ++ String.fromInt b ++ ")"


{-| Returns the `Maybe` as text, with a pair as `showPair` gives it.
-}
showMaybe : Maybe ( Int, Int ) -> String
showMaybe m =
    case m of
        Just p ->
            "Just " ++ showPair p

        Nothing ->
            "Nothing"


{-| Logs one line for each check when it is evaluated.
-}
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


{-| Returns the name of the constructor.
-}
boolStr : Bool -> String
boolStr b =
    if b then
        "True"

    else
        "False"


{-| Returns the `Maybe` as text.
-}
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
