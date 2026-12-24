module SeqDictShapeTest exposing (main)

{-| The hash trie of a SeqDict has a canonical form: below the root no branch is empty or holds just
one entry or one collision, and a collision holds at least two entries. Keys whose hashes differ
thus give a trie of the same shape, whatever operations led to it. After an operation that
broke the form, lookups could still be right, so they would not show the fault.

One set of 500 keys is reached in six ways: by inserting only, by inserting other keys as well and
removing them again, and by `fromList`, `filter`, `union` and `diff`. The checks are that each
result equals the first, by `==` and by `unorderedEquals`, and has 500 entries. With
`ECO_SEQDICT_VALIDATE=1` the native `==` on two different SeqDicts checks the form of both and
aborts if one breaks it.

Among what is not tested: a trie rebuilt because removals left fewer than half of the
insertion-order array's places live. The removals here stop at exactly half. SeqDictCompactionTest
crosses that point.

-}

-- ENV: ECO_SEQDICT_VALIDATE=1
-- CHECK: sameKeys: [True,True,True,True,True,True]
-- CHECK: unordered: [True,True,True,True,True,True]
-- CHECK: sizes: [500,500,500,500,500,500]

import SeqDict exposing (SeqDict)
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| The keys that all six dictionaries end up with.
-}
keys : List Int
keys =
    List.range 1 500


{-| The entries that all six dictionaries end up with: each key mapped to three times itself.
-}
pairs : List ( Int, Int )
pairs =
    List.map (\k -> ( k, k * 3 )) keys


{-| Keys that are put in and taken out again on the way to some of the dictionaries.
-}
extras : List Int
extras =
    List.range 1000 2499


{-| Logs one line for each group of checks.
-}
report : () -> ()
report () =
    let
        inserted =
            List.foldl (\( k, v ) d -> SeqDict.insert k v d) SeqDict.empty pairs

        -- An extra key goes in after each pair, and then the extras leave. The array keeps their
        -- gaps: 500 of its 1,000 places are live, and it is compacted only below half.
        withExtras =
            List.foldl (\( k, v ) d -> SeqDict.insert (k + 999) 0 (SeqDict.insert k v d)) SeqDict.empty pairs
                |> (\d -> List.foldl SeqDict.remove d extras)
                |> (\d -> List.foldl SeqDict.remove d (List.range 1500 2499))

        fromList =
            SeqDict.fromList pairs

        filtered =
            SeqDict.fromList (pairs ++ List.map (\k -> ( k, 0 )) extras)
                |> SeqDict.filter (\k _ -> k <= 500)

        unioned =
            SeqDict.union (SeqDict.fromList (List.drop 250 pairs)) (SeqDict.fromList (List.take 250 pairs))

        diffed =
            SeqDict.diff (SeqDict.fromList (pairs ++ List.map (\k -> ( k, 0 )) extras)) (SeqDict.fromList (List.map (\k -> ( k, () )) extras))

        all =
            [ inserted, withExtras, fromList, filtered, unioned, diffed ]

        _ =
            Debug.log "sameKeys" (List.map (\d -> d == inserted) all)

        _ =
            Debug.log "unordered" (List.map (\d -> SeqDict.unorderedEquals d inserted) all)

        _ =
            Debug.log "sizes" (List.map SeqDict.size all)
    in
    ()
