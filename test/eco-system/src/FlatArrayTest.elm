module FlatArrayTest exposing (main)

{-| Checks eco/system's `FlatArray`, calling each function it exposes at least once. Most calls are
on Int elements, which are stored raw, and a few are on Float, String and record elements.

`slice` is given negative, out-of-range and crossed indexes, which it takes as `Array.slice` does.
`foldl` and `foldr` run over digits that give a different number from each end.

`equality` compares arrays of which one is a prefix of the other, in both orders: elm/core's own
JavaScript `==` would find `[1]` equal to `[1, 2]`, so arrays of different lengths have to be told
apart first. It also compares a slice with an array built directly, and arrays nested in tuples.

-}

-- CHECK: toList: [10,20,30,40,50]
-- CHECK: get: [Nothing,Just 10,Just 50,Nothing]
-- CHECK: slice: [[20,30,40],[40,50],[],[10,20,30,40,50]]
-- CHECK: append: [[10,20,30,40,50,7,7],[7,7],[10,20,30,40,50]]
-- CHECK: indexedMap: [10,21,32,43,54]
-- CHECK: initialize: [[0,1,4,9],[]]
-- CHECK: toIndexedList: [(0,1),(1,2),(2,3),(3,4),(4,5)]
-- CHECK: toArray: [10,20,30,40,50]
-- CHECK: toIndexedArray: [(0,"a"),(1,"b")]
-- CHECK: fromArray: [3,2,1]
-- CHECK: folds: (4,1)
-- CHECK: lengths: [5,0,0]
-- CHECK: isEmpty: [True,False]
-- CHECK: floats: [0.5,1.5]
-- CHECK: records: [Just { name = "b" },Nothing]
-- CHECK: equality: [False,False,True,False,True,True]

import Array
import FlatArray exposing (FlatArray)
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| The array of five Ints that most of the lines read.
-}
a : FlatArray Int
a =
    FlatArray.fromList [ 10, 20, 30, 40, 50 ]


{-| Logs the result of each group of calls.
-}
report : () -> ()
report () =
    let
        _ =
            Debug.log "toList" (FlatArray.toList a)

        _ =
            Debug.log "get" (List.map (\i -> FlatArray.get i a) [ -1, 0, 4, 5 ])

        _ =
            Debug.log "slice" (List.map FlatArray.toList [ FlatArray.slice 1 -1 a, FlatArray.slice -2 99 a, FlatArray.slice 3 1 a, FlatArray.slice 0 5 a ])

        _ =
            Debug.log "append"
                (List.map FlatArray.toList
                    [ FlatArray.append a (FlatArray.repeat 2 7)
                    , FlatArray.append FlatArray.empty (FlatArray.repeat 2 7)
                    , FlatArray.append a FlatArray.empty
                    ]
                )

        _ =
            Debug.log "indexedMap" (FlatArray.toList (FlatArray.indexedMap (\i x -> i + x) a))

        _ =
            Debug.log "initialize" (List.map FlatArray.toList [ FlatArray.initialize 4 (\i -> i * i), FlatArray.initialize -1 identity ])

        _ =
            Debug.log "toIndexedList" (FlatArray.toIndexedList (FlatArray.map (\x -> x // 10) a))

        _ =
            Debug.log "toArray" (Array.toList (FlatArray.toArray a))

        _ =
            Debug.log "toIndexedArray" (Array.toList (FlatArray.toIndexedArray (FlatArray.fromList [ "a", "b" ])))

        _ =
            Debug.log "fromArray" (FlatArray.toList (FlatArray.fromArray (Array.fromList [ 3, 2, 1 ])))

        bits =
            FlatArray.fromList [ 1, 0, 0 ]

        _ =
            Debug.log "folds" ( FlatArray.foldl (\x acc -> acc * 2 + x) 0 bits, FlatArray.foldr (\x acc -> acc * 2 + x) 0 bits )

        _ =
            Debug.log "lengths" [ FlatArray.length a, FlatArray.length FlatArray.empty, FlatArray.length (FlatArray.fromList []) ]

        _ =
            Debug.log "isEmpty" [ FlatArray.isEmpty FlatArray.empty, FlatArray.isEmpty a ]

        _ =
            Debug.log "floats" (FlatArray.toList (FlatArray.map (\x -> toFloat x + 0.5) (FlatArray.fromList [ 0, 1 ])))

        records =
            FlatArray.fromList [ { name = "a" }, { name = "b" } ]

        _ =
            Debug.log "records" [ FlatArray.get 1 records, FlatArray.get 2 records ]

        _ =
            Debug.log "equality"
                [ FlatArray.fromList [ 1 ] == FlatArray.fromList [ 1, 2 ]
                , FlatArray.fromList [ 1, 2 ] == FlatArray.fromList [ 1 ]
                , FlatArray.fromList [ 1, 2 ] == FlatArray.slice 0 2 (FlatArray.fromList [ 1, 2, 3 ])
                , ( 1, FlatArray.fromList [ [ 1 ] ] ) == ( 1, FlatArray.fromList [ [ 1 ], [] ] )
                , FlatArray.empty == FlatArray.fromList []
                , records == FlatArray.fromList [ { name = "a" }, { name = "b" } ]
                ]
    in
    ()
