module ListTemplatesTest exposing (main)

{-| The elm/core List functions eco compiles to templates (plans/eco-span-05): `map`, `map2`, `map3`,
`indexedMap`, `filter`, `filterMap`, `foldl`, `foldr`, `length`, `reverse`, `++`, `concat`, `take` and
`drop`, and `any` and `all` (plans/eco-span-06, stopping at the first decisive element), over empty,
short (under four elements, built as cons cells), one-segment and many-segment lists (510 elements a
segment), with Int, Float, Char and boxed elements, `take` and `drop` with negative and
over-length counts, `map2`/`map3` to the shortest input, `filterMap` with an unboxed and a boxed payload,
and callbacks that are lambdas with captures, top-level functions and functions from a list (unknown at the
call). Only the folds' results pin the order of their calls (`foldl` first to last, `foldr` last to first,
SPAN_014). Recorded from Elm on node.

-}

-- CHECK: map: [2,4,6]
-- CHECK: map long: (1200,1438800,2398)
-- CHECK: map2: [11,22,33]
-- CHECK: map3: (700,733950)
-- CHECK: indexedMap: (1200,1438800)
-- CHECK: filter: (800,480000)
-- CHECK: filter short: [1,3]
-- CHECK: filterMap: (600,3594000)
-- CHECK: filterMap boxed: ["2","4"]
-- CHECK: foldl: 986115
-- CHECK: foldr: 4739715
-- CHECK: foldr long: 301497
-- CHECK: length: [0,3,1200,2400]
-- CHECK: reverse: ([3,2,1],(1200,1199,0))
-- CHECK: append: (2400,1438800,[1,2,3,4])
-- CHECK: concat: (1203,719406,[1,2,3])
-- CHECK: take: ([[],[],[0,1,2]],[1200,511])
-- CHECK: drop: [1200,1197,0,0,689]
-- CHECK: floats: 359700
-- CHECK: chars: "bcd"
-- CHECK: unknown: [[2,3,4],[2,4,6]]
-- CHECK: anyAll: [True,False,True,False,True,True]
-- CHECK: empty: (([],[]),(0,[]))



xs : List Int
xs =
    List.range 0 1199


cells : List Int
cells =
    List.foldl (\x acc -> x :: acc) [] (List.range 0 1199) |> List.foldl (\x acc -> x :: acc) []


stats : List Int -> ( Int, Int, Int )
stats l =
    ( List.length l, List.sum l, Maybe.withDefault -1 (List.head (List.reverse l)) )


step : Int -> Int -> Int
step x acc =
    modBy 1000003 (acc * 31 + x)


double : Int -> Int
double x =
    x * 2


evenTen : Int -> Maybe Int
evenTen x =
    if modBy 2 x == 0 then
        Just (x * 10)

    else
        Nothing


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    k =
                        7

                    _ =
                        Debug.log "map" (List.map double [ 1, 2, 3 ])

                    _ =
                        Debug.log "map long" (stats (List.map (\x -> x * 2 + 0 * k) cells))

                    _ =
                        Debug.log "map2" (List.map2 (+) [ 1, 2, 3, 4 ] [ 10, 20, 30 ])

                    _ =
                        Debug.log "map3" (let r = List.map3 (\a b c -> a + b + c) xs (List.take 700 cells) cells in ( List.length r, List.sum r ))

                    _ =
                        Debug.log "indexedMap" (let r = List.indexedMap (\i x -> i + x) cells in ( List.length r, List.sum r ))

                    _ =
                        Debug.log "filter" (let r = List.filter (\x -> modBy 3 x /= 0) xs in ( List.length r, List.sum r ))

                    _ =
                        Debug.log "filter short" (List.filter (\x -> modBy 2 x == 1) [ 1, 2, 3 ])

                    _ =
                        Debug.log "filterMap" (let r = List.filterMap evenTen cells in ( List.length r, List.sum r ))

                    _ =
                        Debug.log "filterMap boxed" (List.filterMap (\x -> if modBy 2 x == 0 then Just (String.fromInt x) else Nothing) [ 1, 2, 3, 4, 5 ])

                    _ =
                        Debug.log "foldl" (List.foldl (\x acc -> acc * 31 + x) 0 [ 1, 2, 3, 4, 5 ])

                    _ =
                        Debug.log "foldr" (List.foldr (\x acc -> acc * 31 + x) 0 [ 1, 2, 3, 4, 5 ])

                    _ =
                        Debug.log "foldr long" (List.foldr step 7 (List.map double cells))

                    _ =
                        Debug.log "length" [ List.length [], List.length [ 1, 2, 3 ], List.length cells, List.length (cells ++ xs) ]

                    _ =
                        Debug.log "reverse" ( List.reverse [ 1, 2, 3 ], stats (List.reverse xs) |> (\( a, _, c ) -> ( a, Maybe.withDefault -1 (List.head (List.reverse xs)), c )) )

                    _ =
                        Debug.log "append" (let r = cells ++ xs in ( List.length r, List.sum r, [ 1, 2 ] ++ [ 3, 4 ] ))

                    _ =
                        Debug.log "concat" (let r = List.concat [ cells, [], [ 1, 2, 3 ], [] ] in ( List.length r, List.sum r, List.concat [ [], [ 1 ], [ 2, 3 ] ] ))

                    _ =
                        Debug.log "take" ( [ List.take -1 xs, List.take 0 xs, List.take 3 cells ], [ List.length (List.take 5000 xs), List.length (List.take 511 (List.map double xs)) ] )

                    _ =
                        Debug.log "drop" [ List.length (List.drop -2 xs), List.length (List.drop 3 cells), List.length (List.drop 1200 xs), List.length (List.drop 5000 xs), List.length (List.drop 511 (List.map double xs)) ]

                    _ =
                        Debug.log "floats" (List.foldr (+) 0 (List.map (\x -> toFloat x / 2) xs))

                    _ =
                        Debug.log "chars" (String.fromList (List.map (\c -> Char.fromCode (Char.toCode c + 1)) [ 'a', 'b', 'c' ]))

                    _ =
                        Debug.log "unknown" (List.map (\f -> List.map f [ 1, 2, 3 ]) [ (+) 1, double ])

                    _ =
                        Debug.log "anyAll" [ List.any (\x -> x > 1100) cells, List.any (\x -> x > 5000) xs, List.all (\x -> x >= 0) xs, List.all (\x -> x < 600) cells, List.all (\x -> x > 0) [], List.any isNaN [ 1, 0 / 0 ] ]

                    _ =
                        Debug.log "empty" ( ( List.map double [], List.filter (\x -> x > 0) [] ), ( List.foldr (+) 0 [], List.reverse [] ) )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
