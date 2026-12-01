module DirectCallKernelsTest exposing (main)

{-| The kernels that call one closure many times, which eco calls through a `DirectCall` when the
closure fits it and through the general apply otherwise (plans/direct-call-more-kernels.md):
`String.map`/`filter`/`any`/`all`, `Array.initialize`/`map`/`indexedMap`, `List.sortWith`/`sortBy`,
`List.map2` to `map5`. The `Json.Decode` `mapN`/`andThen` callbacks under `list`, `array` and `dict`
are checked too: hoisting them through a `DirectCall` was measured and dropped (under the plan's 5 %
bar), so these cases cover the general path the plan left in place.

Each is called with closures of every argument and result kind (Int, Float, Char, a String, a
record), with captures, partially applied and curried over several stages (which take the general
path), and with more than 16 captured values (likewise). Sorts check stability and Float keys
`-0.0`/`0.0` (equal, so kept in order); a list with a NaN key is sorted twice, by the raw Float and by
a boxed key ordering it the same way, and the two orders must agree. The CHECK lines are elm/core's,
recorded from the JavaScript backend.

-}

-- CHECK: stringMap: (("bcd!","ABC"),("xyz","98,128513,99"))
-- CHECK: stringFilter: (("ac","bd"),("128512",17))
-- CHECK: stringAnyAll: [True,False,True,False,True]
-- CHECK: arrayInit: (([0,2,4,6],[0,0.5,1,1.5]),("abcd",["0","1","2","3"]))
-- CHECK: arrayMap: (([1,3,5,7],[0,1,2,3]),("bcde",[{ k = 0, s = "0!" },{ k = 1, s = "1!" },{ k = 2, s = "2!" }]))
-- CHECK: arrayIndexedMap: ([10,12,14,16],["0a","1b","2c"],[100.5,101.5])
-- CHECK: arrayCaptures: (136,[17,18,19],4)
-- CHECK: sortWith: ([4,3,2,1,0],[(1,"a"),(1,"c"),(2,"b"),(2,"d")],[3,1,2])
-- CHECK: sortWithPartial: ([0,1,2,3,4],[1,2,3])
-- CHECK: sortBy: (([1,2,3],[0.25,0.5,1]),("abc",["a","b","c"],[(1,"b"),(1,"d"),(2,"a"),(2,"c")]))
-- CHECK: sortByZero: ["neg","pos","neg2"]
-- CHECK: sortByNaN: True
-- CHECK: sortByCaptures: [3,2,1]
-- CHECK: mapN: (([5,7,9],[1.5,2.5]),("ad|be",[12,15],[15,20]))
-- CHECK: mapNPartial: ([11,22],[111])
-- CHECK: mapNCaptures: [153,155]
-- CHECK: jsonList: Ok [{ k = 1, s = "a" },{ k = 2, s = "b" }]
-- CHECK: jsonArray: Ok [3,7]
-- CHECK: jsonDict: Ok [("x",2.5),("y",4)]
-- CHECK: jsonAndThen: Ok ["one","two"]
-- CHECK: jsonMap5: Ok [[1,2,3,4,5]]
-- CHECK: jsonFail: Err "Problem with the value at json[1].k:\n\n    \"no\"\n\nExpecting an INT"
-- CHECK: jsonNested: Ok [[1,2],[30]]
-- CHECK: jsonCaptures: Ok [171]

import Array
import Dict
import ConformanceHelp exposing (worker)
import Json.Decode as D


type alias KS =
    { k : Int, s : String }


shiftBy : Int -> Char -> Char
shiftBy n c =
    Char.fromCode (Char.toCode c + n)


{-| Curried over two stages: the closure `String.map` gets takes one argument and returns a function.
-}
stage : Int -> Char -> Char
stage n =
    \c -> Char.fromCode (Char.toCode c + n)


compareOn : (a -> comparable) -> a -> a -> Order
compareOn f a b =
    compare (f a) (f b)


add3 : Int -> Int -> Int -> Int
add3 a b c =
    100 * a + 10 * b + c


main : Program () () ()
main =
    worker report


report : ()
report =
    let
        -- seventeen captured values, more than a DirectCall takes
        ( c1, c2, c3 ) =
            ( 1, 2, 3 )

        ( c4, c5, c6 ) =
            ( 4, 5, 6 )

        ( c7, c8, c9 ) =
            ( 7, 8, 9 )

        ( c10, c11, c12 ) =
            ( 10, 11, 12 )

        ( c13, c14, c15 ) =
            ( 13, 14, 15 )

        ( c16, c17 ) =
            ( 16, 17 )

        sumCaptures =
            \x -> x + c1 + c2 + c3 + c4 + c5 + c6 + c7 + c8 + c9 + c10 + c11 + c12 + c13 + c14 + c15 + c16 + c17 - 153

        offset =
            1

        _ =
            Debug.log "stringMap"
                ( ( String.map (\c -> Char.fromCode (Char.toCode c + offset)) "abc" ++ "!"
                  , String.map Char.toUpper "abc"
                  )
                , ( String.map (stage 23) "abc"
                  , String.map (shiftBy 1) "a\u{1F600}b" |> String.toList |> List.map Char.toCode |> List.map String.fromInt |> String.join ","
                  )
                )

        _ =
            Debug.log "stringFilter"
                ( ( String.filter (\c -> c == 'a' || c == 'c') "abcd"
                  , String.filter (\c -> List.member c [ 'b', 'd' ]) "abcd"
                  )
                , ( String.filter (\c -> Char.toCode c > 0xFFFF) "a\u{1F600}b" |> String.toList |> List.map Char.toCode |> List.map String.fromInt |> String.join ","
                  , String.length (String.filter (\c -> sumCaptures (Char.toCode c) > 0) (String.repeat 17 "q"))
                  )
                )

        _ =
            Debug.log "stringAnyAll"
                [ String.any Char.isDigit "ab3"
                , String.any (\c -> c == 'z') "abc"
                , String.all Char.isLower "abc"
                , String.all (\c -> c /= 'b') "abc"
                , String.any (\c -> sumCaptures (Char.toCode c) == 0x1F600) "a\u{1F600}"
                ]

        ints =
            Array.initialize 4 (\i -> i * 2)

        _ =
            Debug.log "arrayInit"
                ( ( Array.toList ints
                  , Array.toList (Array.initialize 4 (\i -> toFloat i / 2))
                  )
                , ( String.fromList (Array.toList (Array.initialize 4 (\i -> Char.fromCode (97 + i))))
                  , Array.toList (Array.initialize 4 String.fromInt)
                  )
                )

        _ =
            Debug.log "arrayMap"
                ( ( Array.toList (Array.map (\x -> x + offset) ints)
                  , Array.toList (Array.map (\x -> x // 2) ints)
                  )
                , ( String.fromList (Array.toList (Array.map (shiftBy 1) (Array.fromList [ 'a', 'b', 'c', 'd' ])))
                  , Array.toList (Array.map (\r -> { r | s = r.s ++ "!" }) (Array.initialize 3 (\i -> KS i (String.fromInt i))))
                  )
                )

        _ =
            Debug.log "arrayIndexedMap"
                ( Array.toList (Array.indexedMap (\i x -> x + i + 10 - i) ints)
                , Array.toList (Array.indexedMap (\i c -> String.fromInt i ++ String.fromChar c) (Array.fromList [ 'a', 'b', 'c' ]))
                , Array.toList (Array.indexedMap (\i f -> f + toFloat i + 100) (Array.fromList [ 0.5, 0.5 ]))
                )

        _ =
            Debug.log "arrayCaptures"
                ( Array.foldl (+) 0 (Array.initialize 16 (\i -> sumCaptures i + 1))
                , Array.toList (Array.map sumCaptures (Array.fromList [ 17, 18, 19 ]))
                , Array.length (Array.indexedMap (\i x -> sumCaptures i + x) ints)
                )

        _ =
            Debug.log "sortWith"
                ( List.sortWith (\a b -> compare b a) [ 2, 0, 4, 1, 3 ]
                , List.sortWith (\( a, _ ) ( b, _ ) -> compare a b) [ ( 2, "b" ), ( 1, "a" ), ( 2, "d" ), ( 1, "c" ) ]
                , List.sortWith (\a b -> compare (sumCaptures b) (sumCaptures a)) [ 1, 3, 2 ] |> List.reverse |> List.sortWith (\a b -> compare (modBy 3 a) (modBy 3 b))
                )

        _ =
            Debug.log "sortWithPartial"
                ( List.sortWith (compareOn identity) [ 3, 1, 4, 0, 2 ]
                , List.sortWith (compareOn (\x -> x)) [ 3, 1, 2 ]
                )

        _ =
            Debug.log "sortBy"
                ( ( List.sortBy negate [ 1, 3, 2 ] |> List.reverse
                  , List.sortBy (\f -> f * 2) [ 1, 0.25, 0.5 ]
                  )
                , ( String.fromList (List.sortBy Char.toCode [ 'c', 'a', 'b' ])
                  , List.sortBy identity [ "c", "a", "b" ]
                  , List.sortBy Tuple.first [ ( 2, "a" ), ( 1, "b" ), ( 2, "c" ), ( 1, "d" ) ]
                  )
                )

        _ =
            Debug.log "sortByZero"
                (List.map Tuple.second (List.sortBy Tuple.first [ ( -0.0, "neg" ), ( 0.0, "pos" ), ( -0.0, "neg2" ) ]))

        nan =
            0 / 0

        withNaN =
            [ ( 3.5, 0 ), ( nan, 1 ), ( 1.5, 2 ), ( nan, 3 ), ( -2, 4 ), ( 1.5, 5 ) ]

        _ =
            Debug.log "sortByNaN"
                (List.map Tuple.second (List.sortBy Tuple.first withNaN)
                    == List.map Tuple.second (List.sortBy (\( f, _ ) -> ( f, 0 )) withNaN)
                )

        _ =
            Debug.log "sortByCaptures" (List.sortBy (\x -> negate (sumCaptures x)) [ 1, 3, 2 ])

        _ =
            Debug.log "mapN"
                ( ( List.map2 (+) [ 1, 2, 3 ] [ 4, 5, 6 ]
                  , List.map2 (\a b -> a + b + 0.5) [ 0, 1 ] [ 1, 1 ]
                  )
                , ( String.join "|" (List.map2 (\a b -> String.fromList [ a, b ]) [ 'a', 'b' ] [ 'd', 'e' ])
                  , List.map4 (\a b c d -> a + b + c + d) [ 1, 2 ] [ 3, 4 ] [ 5, 6 ] [ 3, 3 ]
                  , List.map5 (\a b c d e -> a + b + c + d + e) [ 1, 2 ] [ 2, 3 ] [ 3, 4 ] [ 4, 5 ] [ 5, 6 ]
                  )
                )

        _ =
            Debug.log "mapNPartial"
                ( List.map2 (add3 0) [ 1, 2 ] [ 1, 2 ]
                , List.map3 add3 [ 1 ] [ 1 ] [ 1 ]
                )

        _ =
            Debug.log "mapNCaptures" (List.map2 (\a b -> sumCaptures (a + b) + 150) [ 1, 2 ] [ 2, 3 ])

        _ =
            Debug.log "jsonList" (D.decodeString (D.list (D.map2 KS (D.field "k" D.int) (D.field "s" D.string))) "[{\"k\":1,\"s\":\"a\"},{\"k\":2,\"s\":\"b\"}]")

        _ =
            Debug.log "jsonArray" (D.decodeString (D.array (D.map2 (+) (D.index 0 D.int) (D.index 1 D.int))) "[[1,2],[3,4]]" |> Result.map Array.toList)

        _ =
            Debug.log "jsonDict" (D.decodeString (D.dict (D.map (\f -> f + offset) D.float)) "{\"x\":1.5,\"y\":3}" |> Result.map Dict.toList)

        _ =
            Debug.log "jsonAndThen"
                (D.decodeString
                    (D.list
                        (D.int
                            |> D.andThen
                                (\n ->
                                    if n == 1 then
                                        D.succeed "one"

                                    else
                                        D.succeed "two"
                                )
                        )
                    )
                    "[1,2]"
                )

        _ =
            Debug.log "jsonMap5"
                (D.decodeString (D.list (D.map5 (\a b c d e -> [ a, b, c, d, e ]) (D.index 0 D.int) (D.index 1 D.int) (D.index 2 D.int) (D.index 3 D.int) (D.index 4 D.int))) "[[1,2,3,4,5]]")

        _ =
            Debug.log "jsonFail"
                (D.decodeString (D.list (D.map2 KS (D.field "k" D.int) (D.field "s" D.string))) "[{\"k\":1,\"s\":\"a\"},{\"k\":\"no\",\"s\":\"b\"}]"
                    |> Result.mapError D.errorToString
                )

        _ =
            Debug.log "jsonNested" (D.decodeString (D.list (D.field "xs" (D.list (D.map2 (+) (D.index 0 D.int) (D.index 1 D.int))))) "[{\"xs\":[[0,1],[1,1]]},{\"xs\":[[10,20]]}]")

        _ =
            Debug.log "jsonCaptures" (D.decodeString (D.list (D.map sumCaptures D.int)) "[171]")
    in
    ()
