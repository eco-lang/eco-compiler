module SeqDictEqualityTest exposing (main)

{-| `==` on SeqDicts and SeqSets compares their entries in insertion order, not their insides.

Removing an entry leaves a gap in a SeqDict's insertion-order array, so a SeqDict that had an entry
removed and one built without it hold the same entries but differ in structure. A `==` that compared
field by field would call them different. Natively the comparison is `seqDictEq`
(elm-kernel/src/core/Utils.cpp); on JavaScript it is the kernel override
compiler/kernel-overrides/SeqDictEquality.js, which uses eco/system's FNV kernel.

  - `hole`, `holeSet`: equal with and without a gap, for a SeqDict and a SeqSet.
  - `order`, `value`: the same entries in another order, or one other value, are not equal.
  - `nested`: SeqDicts inside a `Just`, a tuple and a list compare the same way.
  - `dictKey`, `dictKeyOrder`: equal Dicts filled in different orders are one key. (The two Dicts
    here end up with the same tree, so equal Dicts with different trees are not tested.)
  - `seqDictKey`: a SeqDict with a gap and its equal without one are one key.
  - `compacted`: a SeqDict from which 900 of 1,000 entries were removed, which compacts the array on
    the way and leaves some gaps at the end, equals a fresh one, and so does the SeqSet of its keys.

-}

-- ENV: ECO_SEQDICT_VALIDATE=1
-- CHECK: hole: True
-- CHECK: holeSet: True
-- CHECK: order: False
-- CHECK: value: False
-- CHECK: nested: True
-- CHECK: dictKey: True
-- CHECK: dictKeyOrder: ["b","a"]
-- CHECK: seqDictKey: Just "s"
-- CHECK: compacted: (True,True)

import Dict
import SeqDict
import SeqSet
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Logs one line for each group of checks.
-}
report : () -> ()
report () =
    let
        withHole =
            SeqDict.fromList [ ( 1, "a" ), ( 2, "b" ), ( 3, "c" ) ] |> SeqDict.remove 2

        withoutHole =
            SeqDict.fromList [ ( 1, "a" ), ( 3, "c" ) ]

        _ =
            Debug.log "hole" (withHole == withoutHole)

        _ =
            Debug.log "holeSet" (SeqSet.remove 2 (SeqSet.fromList [ 1, 2, 3 ]) == SeqSet.fromList [ 1, 3 ])

        _ =
            Debug.log "order" (withoutHole == SeqDict.fromList [ ( 3, "c" ), ( 1, "a" ) ])

        _ =
            Debug.log "value" (withHole == SeqDict.fromList [ ( 1, "a" ), ( 3, "x" ) ])

        _ =
            Debug.log "nested" (Just ( withHole, [ withHole ] ) == Just ( withoutHole, [ withoutHole ] ))

        -- Dicts filled in different orders can differ in their trees, and must still hash alike.
        -- These two, of three keys, have the same tree.
        keyA =
            Dict.fromList [ ( 1, "x" ), ( 2, "y" ), ( 3, "z" ) ]

        keyA2 =
            Dict.fromList [ ( 3, "z" ), ( 1, "x" ), ( 2, "y" ) ]

        byDict =
            SeqDict.fromList [ ( keyA, "a" ) ]

        _ =
            Debug.log "dictKey" (SeqDict.get keyA2 byDict == Just "a")

        _ =
            Debug.log "dictKeyOrder"
                (SeqDict.fromList [ ( Dict.singleton 9 "b", "b" ), ( keyA, "a" ) ]
                    |> SeqDict.insert keyA2 "a"
                    |> SeqDict.values
                )

        -- A SeqDict with a hole, used as a key, must hash as the equal SeqDict without it does.
        _ =
            Debug.log "seqDictKey"
                (SeqDict.get (SeqDict.fromList [ ( 1, "a" ), ( 3, "c" ) ]) (SeqDict.singleton withHole "s"))

        -- The removals compact the array several times; those after the last compaction leave gaps.
        compacted =
            List.foldl SeqDict.remove (SeqDict.fromList (List.map (\i -> ( i, i )) (List.range 1 1000))) (List.range 1 900)

        fresh =
            SeqDict.fromList (List.map (\i -> ( i, i )) (List.range 901 1000))

        _ =
            Debug.log "compacted" ( compacted == fresh, SeqSet.fromList (SeqDict.keys compacted) == SeqSet.fromList (List.range 901 1000) )
    in
    ()
