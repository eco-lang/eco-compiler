module SeqSetTest exposing (main)

{-| The order of a SeqSet's values is part of what its functions promise, and a wrong order is easy
to miss, since `member` still works. The test calls the functions on small sets and logs what they
give. The rules it checks:

  - a duplicate keeps the place of its first occurrence;
  - a value that was removed and is inserted again goes to the end;
  - `union` gives the second set's values first, in their order, then those that only the first has;
  - `intersect` and `diff` keep the first set's order;
  - values that `map` makes equal keep the place of the first;
  - `==` compares the order, and `unorderedEquals` does not;
  - values that are not `comparable`, here a custom type with a record inside, can be members.

-}

-- ENV: ECO_SEQDICT_VALIDATE=1
-- CHECK: fromList: [3,1,2]
-- CHECK: insertKeepsPosition: [3,1,2]
-- CHECK: reinsertAppends: [1,2,3]
-- CHECK: member: [True,False]
-- CHECK: size: [3,0]
-- CHECK: union: [2,3,1]
-- CHECK: intersect: [3,1]
-- CHECK: diff: [3,2]
-- CHECK: mapCollapses: [1,0]
-- CHECK: filter: [3,1]
-- CHECK: partition: ([3,1],[2])
-- CHECK: folds: ([2,1,3],[3,1,2])
-- CHECK: equality: [False,True,True]
-- CHECK: anyKey: [True,True,False]

import SeqSet exposing (SeqSet)
import System
import Task


{-| The values 3, 1 and 2, in that order; the list it is made from repeats 1.
-}
s : SeqSet Int
s =
    SeqSet.fromList [ 3, 1, 2, 1 ]


{-| A type whose values are not `comparable`.
-}
type Shape
    = Circle Float
    | Rect { w : Int, h : Int }


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Logs one line for each group of checks.
-}
report : () -> ()
report () =
    let
        _ =
            Debug.log "fromList" (SeqSet.toList s)

        _ =
            Debug.log "insertKeepsPosition" (SeqSet.toList (SeqSet.insert 3 s))

        _ =
            Debug.log "reinsertAppends" (s |> SeqSet.remove 3 |> SeqSet.insert 3 |> SeqSet.toList)

        _ =
            Debug.log "member" [ SeqSet.member 2 s, SeqSet.member 5 s ]

        _ =
            Debug.log "size" [ SeqSet.size s, SeqSet.size (SeqSet.remove 7 (SeqSet.singleton 7)) ]

        _ =
            Debug.log "union" (SeqSet.toList (SeqSet.union (SeqSet.fromList [ 1, 2 ]) (SeqSet.fromList [ 2, 3 ])))

        _ =
            Debug.log "intersect" (SeqSet.toList (SeqSet.intersect s (SeqSet.fromList [ 1, 3, 9 ])))

        _ =
            Debug.log "diff" (SeqSet.toList (SeqSet.diff s (SeqSet.fromList [ 1 ])))

        _ =
            Debug.log "mapCollapses" (SeqSet.toList (SeqSet.map (modBy 2) (SeqSet.fromList [ 3, 1, 2, 4 ])))

        _ =
            Debug.log "filter" (SeqSet.toList (SeqSet.filter (\x -> x /= 2) s))

        _ =
            Debug.log "partition" (SeqSet.partition (\x -> x /= 2) s |> Tuple.mapBoth SeqSet.toList SeqSet.toList)

        _ =
            Debug.log "folds" ( SeqSet.foldl (::) [] s, SeqSet.foldr (::) [] s )

        _ =
            Debug.log "equality"
                [ SeqSet.fromList [ 1, 2 ] == SeqSet.fromList [ 2, 1 ]
                , SeqSet.unorderedEquals (SeqSet.fromList [ 1, 2 ]) (SeqSet.fromList [ 2, 1 ])
                , SeqSet.fromList [ 1, 2 ] == SeqSet.insert 2 (SeqSet.singleton 1)
                ]

        shapes =
            SeqSet.fromList [ Circle 1.5, Rect { w = 2, h = 3 } ]

        _ =
            Debug.log "anyKey"
                [ SeqSet.member (Rect { h = 3, w = 2 }) shapes
                , SeqSet.member (Circle (3 / 2)) shapes
                , SeqSet.member (Rect { w = 3, h = 2 }) shapes
                ]
    in
    ()
