module ArrayTemplateKindsTest exposing (main)

{-| `Array.map`, `indexedMap`, `initialize`, `foldl` and `foldr` over arrays of `Int`, `Float`,
`Char`, `String` and `Maybe Int` elements, with results of each kind, including maps that change the
kind (`Int -> Float`, `Int -> String`, `String -> Int`, `Char -> Int`), at sizes 0, 1, 32, 33 and
1000 (plans/eco-span-03-jsarray.md, P0). Each line prints a size and a checksum or a few elements,
so an element read or written in the wrong kind, or a lost element, changes it.

Recorded from Elm on node.

-}

-- CHECK: kinds: "1000 | int>int 6988000 | int>float 1746750 | int>string -3,6990 | float>float 374625 | float>int 125000 | char>char AL | char>int 109416 | string>int 2890 | string>string 0!,999! | maybe>int 332333 | imap 2328336000 | imap-float 624375 | imap-char Al | init-string , | init-char AL | foldl-float 499 | foldr-float 0.5 | foldl-char 454996 | foldr-char 711294 | foldl-string 012345678910 | foldr-string 999998997996 | foldr-maybe 332667 | foldl-record -3..6990"
-- CHECK: kinds: "33 | int>int 7227 | int>float 1798.5 | int>string -3,221 | float>float 396 | float>int 136 | char>char AG | char>int 3547 | string>int 56 | string>string 0!,32! | maybe>int 352 | imap 78496 | imap-float 660 | imap-char AG | init-string ,abab | init-char AG | foldl-float 15.50000000023283 | foldr-float 0.49999999813735485 | foldl-char 384436 | foldr-char 608316 | foldl-string 012345678910 | foldr-string 323130292827 | foldr-maybe 363 | foldl-record -3..221"
-- CHECK: kinds: "32 | int>int 6784 | int>float 1688 | int>string -3,214 | float>float 372 | float>int 128 | char>char AF | char>int 3444 | string>int 54 | string>string 0!,31! | maybe>int 320 | imap 71424 | imap-float 620 | imap-char Af | init-string ,ab | init-char AF | foldl-float 15.000000000465661 | foldr-float 0.499999996391125 | foldl-char 128111 | foldr-char 389303 | foldl-string 012345678910 | foldr-string 313029282726 | foldr-maybe 331 | foldl-record -3..214"
-- CHECK: kinds: "1 | int>int -5 | int>float -1.5 | int>string -3,-3 | float>float 0 | float>int 0 | char>char AA | char>int 97 | string>int 1 | string>string 0!,0! | maybe>int -1 | imap 0 | imap-float 0 | imap-char AA | init-string , | init-char AA | foldl-float 0.5 | foldr-float 0.5 | foldl-char 97 | foldr-char 97 | foldl-string 0 | foldr-string 0 | foldr-maybe 0 | foldl-record -3..0"
-- CHECK: kinds: "0 | int>int 0 | int>float 0 | int>string  | float>float 0 | float>int 0 | char>char  | char>int 0 | string>int 0 | string>string  | maybe>int 0 | imap 0 | imap-float 0 | imap-char  | init-string  | init-char  | foldl-float 1 | foldr-float 1 | foldl-char 0 | foldr-char 0 | foldl-string  | foldr-string  | foldr-maybe 0 | foldl-record 0..0"

import Array exposing (Array)


sizes : List Int
sizes =
    [ 0, 1, 32, 33, 1000 ]


ints : Int -> Array Int
ints n =
    Array.initialize n (\i -> i * 7 - 3)


floats : Int -> Array Float
floats n =
    Array.initialize n (\i -> toFloat i * 0.25)


chars : Int -> Array Char
chars n =
    Array.initialize n (\i -> Char.fromCode (97 + modBy 26 i))


strings : Int -> Array String
strings n =
    Array.initialize n String.fromInt


maybes : Int -> Array (Maybe Int)
maybes n =
    Array.initialize n
        (\i ->
            if modBy 3 i == 0 then
                Nothing

            else
                Just i
        )


sumInts : Array Int -> Int
sumInts =
    Array.foldl (+) 0


sumFloats : Array Float -> Float
sumFloats =
    Array.foldl (+) 0


ends : Array a -> List a
ends arr =
    List.filterMap identity [ Array.get 0 arr, Array.get (Array.length arr - 1) arr ]


line : Int -> String
line n =
    String.join " | "
        [ String.fromInt n
        , "int>int " ++ String.fromInt (sumInts (Array.map (\x -> x * 2 + 1) (ints n)))
        , "int>float " ++ String.fromFloat (sumFloats (Array.map (\x -> toFloat x / 2) (ints n)))
        , "int>string " ++ String.join "," (ends (Array.map String.fromInt (ints n)))
        , "float>float " ++ String.fromFloat (sumFloats (Array.map (\x -> x * 3) (floats n)))
        , "float>int " ++ String.fromInt (sumInts (Array.map round (floats n)))
        , "char>char " ++ String.fromList (ends (Array.map Char.toUpper (chars n)))
        , "char>int " ++ String.fromInt (sumInts (Array.map Char.toCode (chars n)))
        , "string>int " ++ String.fromInt (sumInts (Array.map String.length (strings n)))
        , "string>string " ++ String.join "," (ends (Array.map (\s -> s ++ "!") (strings n)))
        , "maybe>int " ++ String.fromInt (sumInts (Array.map (Maybe.withDefault -1) (maybes n)))
        , "imap " ++ String.fromInt (sumInts (Array.indexedMap (\i x -> i * x) (ints n)))
        , "imap-float " ++ String.fromFloat (sumFloats (Array.indexedMap (\i x -> toFloat i + x) (floats n)))
        , "imap-char " ++ String.fromList (ends (Array.indexedMap (\i c -> if modBy 2 i == 0 then Char.toUpper c else c) (chars n)))
        , "init-string " ++ String.join "," (ends (Array.initialize n (\i -> String.repeat (modBy 3 i) "ab")))
        , "init-char " ++ String.fromList (ends (Array.initialize n (\i -> Char.fromCode (65 + modBy 26 i))))
        , "foldl-float " ++ String.fromFloat (Array.foldl (\x acc -> acc * 0.5 + x) 1 (floats n))
        , "foldr-float " ++ String.fromFloat (Array.foldr (\x acc -> acc * 0.5 + x) 1 (floats n))
        , "foldl-char " ++ String.fromInt (Array.foldl (\c acc -> modBy 1000003 (acc * 3 + Char.toCode c)) 0 (chars n))
        , "foldr-char " ++ String.fromInt (Array.foldr (\c acc -> modBy 1000003 (acc * 3 + Char.toCode c)) 0 (chars n))
        , "foldl-string " ++ String.left 12 (Array.foldl (\s acc -> acc ++ s) "" (strings n))
        , "foldr-string " ++ String.left 12 (Array.foldr (\s acc -> acc ++ s) "" (strings n))
        , "foldr-maybe " ++ String.fromInt (Array.foldr (\m acc -> acc + Maybe.withDefault 0 m) 0 (maybes n))
        , "foldl-record " ++ (Array.foldl (\x r -> { lo = min r.lo x, hi = max r.hi x }) { lo = 0, hi = 0 } (ints n) |> (\r -> String.fromInt r.lo ++ ".." ++ String.fromInt r.hi))
        ]


main : Program () () ()
main =
    let
        _ =
            List.map (\n -> Debug.log "kinds" (line n)) sizes
    in
    Platform.worker { init = \_ -> ( (), Cmd.none ), update = \_ m -> ( m, Cmd.none ), subscriptions = \_ -> Sub.none }
