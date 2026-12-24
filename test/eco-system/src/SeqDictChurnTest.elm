module SeqDictChurnTest exposing (main)

{-| SeqDicts with tens of thousands of entries, and long runs of removals. A fault in a deep trie,
or in the gaps that removals leave in the insertion-order array, might not show in a small
dictionary. The sizes are meant to make garbage collections run during the builds.

  - `built`, `stringKeys`: 50,000 Int keys and 20,000 String keys are all found, with their values.
  - `afterRemovingOdds`, `orderAfterCompaction`, `firstAndLast`, `sameAsFresh`: with the 25,000 odd
    keys removed, the even ones are found, the odd ones are not, the order is kept, and `toList`
    gives what it gives for a SeqDict built without the odd keys (`==` on the SeqDicts themselves is
    in SeqDictEqualityTest).
  - `appendAfterCompaction`: a removed key that is inserted again goes to the end.
  - `churnToEmpty`: 30,000 rounds of inserting a key and removing the one before it, then removing
    the last, leave an empty SeqDict that still takes a new key.
  - `setChurn`: a SeqSet from which old values are removed as new ones go in keeps the last 1,000,
    in order.

A SeqDict compacts its array when, before a removal, fewer than half of the places are live. Only
`churnToEmpty` gets there: the removal of the odd keys and `setChurn` stop at about half, whatever
the labels say. SeqDictCompactionTest is the test of compaction.

-}

-- ENV: ECO_SEQDICT_VALIDATE=1
-- CHECK: built: (50000,True)
-- CHECK: stringKeys: (20000,True)
-- CHECK: afterRemovingOdds: (25000,True,True)
-- CHECK: orderAfterCompaction: True
-- CHECK: firstAndLast: ([2,4,6],[49996,49998,50000])
-- CHECK: sameAsFresh: True
-- CHECK: appendAfterCompaction: [49998,50000,1]
-- CHECK: churnToEmpty: (0,True,[7])
-- CHECK: setChurn: (1000,True)

import SeqDict exposing (SeqDict)
import SeqSet
import System
import Task


{-| The number of entries in `ints`.
-}
n : Int
n =
    50000


{-| The keys 1 to `n` in order, each mapped to its double.
-}
ints : SeqDict Int Int
ints =
    List.foldl (\i acc -> SeqDict.insert i (i * 2) acc) SeqDict.empty (List.range 1 n)


{-| Returns the last three elements of a list, or the whole list when it is shorter.
-}
lastThree : List a -> List a
lastThree xs =
    List.drop (List.length xs - 3) xs


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Logs one line for each group of checks.
-}
report : () -> ()
report () =
    let
        _ =
            Debug.log "built"
                ( SeqDict.size ints, List.all (\i -> SeqDict.get i ints == Just (i * 2)) (List.range 1 n) )

        strs =
            List.foldl (\i acc -> SeqDict.insert ("key-" ++ String.fromInt i) i acc) SeqDict.empty (List.range 1 20000)

        _ =
            Debug.log "stringKeys"
                ( SeqDict.size strs, List.all (\i -> SeqDict.get ("key-" ++ String.fromInt i) strs == Just i) (List.range 1 20000) )

        -- Leaves 25,000 gaps in the array: exactly half of it stays live, so it is never compacted.
        evens =
            List.foldl
                (\i acc ->
                    if modBy 2 i == 1 then
                        SeqDict.remove i acc

                    else
                        acc
                )
                ints
                (List.range 1 n)

        _ =
            Debug.log "afterRemovingOdds"
                ( SeqDict.size evens
                , List.all (\i -> SeqDict.get i evens == Just (i * 2)) (List.range 1 (n // 2) |> List.map ((*) 2))
                , List.all (\i -> not (SeqDict.member i evens)) (List.range 0 (n // 2 - 1) |> List.map (\k -> 2 * k + 1))
                )

        evenKeys =
            SeqDict.keys evens

        _ =
            Debug.log "orderAfterCompaction" (evenKeys == List.map ((*) 2) (List.range 1 (n // 2)))

        _ =
            Debug.log "firstAndLast" ( List.take 3 evenKeys, lastThree evenKeys )

        fresh =
            SeqDict.fromList (List.map (\i -> ( 2 * i, 4 * i )) (List.range 1 (n // 2)))

        _ =
            Debug.log "sameAsFresh" (SeqDict.toList evens == SeqDict.toList fresh)

        _ =
            Debug.log "appendAfterCompaction" (lastThree (SeqDict.keys (SeqDict.insert 1 2 evens)))

        -- At most two keys are live at a time, so the array is compacted many times over.
        churned =
            List.foldl (\i acc -> acc |> SeqDict.insert i i |> SeqDict.remove (i - 1)) SeqDict.empty (List.range 1 30000)
                |> SeqDict.remove 30000

        _ =
            Debug.log "churnToEmpty"
                ( SeqDict.size churned, SeqDict.isEmpty churned, SeqDict.keys (SeqDict.insert 7 7 churned) )

        set =
            List.foldl (\i acc -> SeqSet.remove (i - 1000) (SeqSet.insert i acc)) SeqSet.empty (List.range 1 2000)

        _ =
            Debug.log "setChurn" ( SeqSet.size set, SeqSet.toList set == List.range 1001 2000 )
    in
    ()
