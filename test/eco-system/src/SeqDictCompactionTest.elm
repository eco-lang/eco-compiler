module SeqDictCompactionTest exposing (main)

{-| Removing a key from a SeqDict leaves a gap in its insertion-order array. When, before a removal,
fewer than half of the array's places are live, the array is compacted: the entries are renumbered
and the trie is rebuilt to match. A fault there could lose or reorder entries, but only after many
removals.

A SeqDict of 10 entries is compacted at its 7th removal, when 4 of 10 places are live.

  - `remove`, `removeReads`: the keys after each of 8 removals; then order, lookups, size, `==` with
    a freshly built SeqDict, an insert at the end, and the removed keys being absent.
  - `updateToNothing`, `updateReads`: 7 removals through `update`; then order, lookups and size.
  - `diff`, `diffReads`: a `diff` by 5 keys, which rebuilds the SeqDict in one pass.
  - `diffIncremental`: a `diff` by few enough keys to remove them one at a time, crossing the point
    of compaction on the way.
  - `absent`: removing a key that is not there changes nothing, before and after compaction.

`updateReads` and `diffReads` drop the last result of `reads`, the `==` with a fresh SeqDict. That
`==` still runs, and with `ECO_SEQDICT_VALIDATE=1` it checks the structure of both natively.

-}

-- ENV: ECO_SEQDICT_VALIDATE=1
-- CHECK: remove: [[1,2,3,4,5,6,7,8,9,10],[2,3,4,5,6,7,8,9,10],[3,4,5,6,7,8,9,10],[4,5,6,7,8,9,10],[5,6,7,8,9,10],[6,7,8,9,10],[7,8,9,10],[8,9,10],[9,10]]
-- CHECK: removeReads: [True,True,True,True]
-- CHECK: updateToNothing: [8,9,10]
-- CHECK: updateReads: [True,True,True]
-- CHECK: diff: [1,3,5,7,9]
-- CHECK: diffReads: [True,True,True]
-- CHECK: absent: [True,True,True]
-- CHECK: diffIncremental: (92,True,True)

import SeqDict exposing (SeqDict)
import System
import Task


{-| The keys 1 to 10, each mapped to ten times itself.
-}
ten : SeqDict Int Int
ten =
    SeqDict.fromList (List.map (\i -> ( i, i * 10 )) (List.range 1 10))


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Returns whether `d` has the keys `live` in that order, finds each with ten times itself as its
value, has the right size, and equals a SeqDict built from `live`.
-}
reads : SeqDict Int Int -> List Int -> List Bool
reads d live =
    [ SeqDict.keys d == live
    , List.all (\k -> SeqDict.get k d == Just (k * 10)) live
    , SeqDict.size d == List.length live
    , d == SeqDict.fromList (List.map (\k -> ( k, k * 10 )) live)
    ]


{-| Logs one line for each group of checks.
-}
report : () -> ()
report () =
    let
        steps =
            List.foldl (\k acc -> SeqDict.remove k (Maybe.withDefault ten (List.head acc)) :: acc) [ ten ] (List.range 1 8)
                |> List.reverse

        _ =
            Debug.log "remove" (List.map SeqDict.keys steps)

        afterEight =
            Maybe.withDefault ten (List.head (List.reverse steps))

        appended =
            SeqDict.insert 99 990 afterEight

        _ =
            Debug.log "removeReads"
                [ reads afterEight (List.range 9 10) == [ True, True, True, True ]
                , SeqDict.keys appended == List.range 9 10 ++ [ 99 ]
                , SeqDict.get 99 appended == Just 990
                , List.all (\k -> SeqDict.get k afterEight == Nothing) (List.range 1 8)
                ]

        viaUpdate =
            List.foldl (\k d -> SeqDict.update k (\_ -> Nothing) d) ten (List.range 1 7)

        _ =
            Debug.log "updateToNothing" (SeqDict.keys viaUpdate)

        _ =
            Debug.log "updateReads" (List.take 3 (reads viaUpdate (List.range 8 10)))

        evens =
            SeqDict.fromList (List.map (\i -> ( i * 2, () )) (List.range 1 5))

        viaDiff =
            SeqDict.diff ten evens

        _ =
            Debug.log "diff" (SeqDict.keys viaDiff)

        _ =
            Debug.log "diffReads" (List.take 3 (reads viaDiff [ 1, 3, 5, 7, 9 ]))

        -- 200 entries, 95 removed (no compaction yet: 105 of 200 live), then a diff by 13 keys, few
        -- enough to be removed one at a time, which crosses the half-live point on the way
        holed =
            List.foldl SeqDict.remove (SeqDict.fromList (List.map (\i -> ( i, i * 10 )) (List.range 1 200))) (List.range 1 95)

        diffedOneByOne =
            SeqDict.diff holed (SeqDict.fromList (List.map (\i -> ( i, () )) (List.range 96 108)))

        _ =
            Debug.log "diffIncremental"
                ( SeqDict.size diffedOneByOne
                , SeqDict.keys diffedOneByOne == List.range 109 200
                , diffedOneByOne == SeqDict.fromList (List.map (\i -> ( i, i * 10 )) (List.range 109 200))
                )

        _ =
            Debug.log "absent"
                [ SeqDict.remove 99 ten == ten
                , SeqDict.keys (SeqDict.remove 99 afterEight) == List.range 9 10
                , SeqDict.update 42 (\_ -> Nothing) ten == ten
                ]
    in
    ()
