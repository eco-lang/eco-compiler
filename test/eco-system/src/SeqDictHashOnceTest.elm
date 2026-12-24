module SeqDictHashOnceTest exposing (main)

{-| A function that uses one key in several SeqDict or SeqSet operations need hash it only once, and
the compiler merges the repeated hashes (the hash mode of `Compiler.MonoOpt.Cse`, which looks
through the `let` aliases that inlining the SeqDict wrappers leaves). A wrong merge would give a key
another key's hash: a missed lookup, a duplicate entry, or an entry in the wrong place in the trie.
The checks are of sizes, values and lookups. No SeqDict is compared by `==` here, so the native
check of the trie that `ECO_SEQDICT_VALIDATE=1` turns on does not run.

The key shapes are custom-type trees, `( String, Int )` tuples with long Strings, records with a
long String field, Strings, and among those three Strings that share a hash natively (as in
SeqDictCollisionTest). Tuples and records are there because their hashes are generated from the
type, and the merge must come before that.

  - `trees`, `tuples`, `records`, `strings`: `probe`, a `get` and then an `insert` on a miss, over a
    list with repeated keys. The logged pair is the size and the sum of the values.
  - `inAll`: `member` of one key in three SeqDicts.
  - `sets`: `SeqSet.insert` and then `SeqSet.member` of one key.
  - `absent`: a set holding one String does not have another.

Among what is not tested: that hashes are merged at all.
`compiler/tests/Compiler/MonoOpt/CseTest.elm` tests that, and the pass can print a report. A twin of
this test with the merge off is not possible with an `ENV` line, which sets the environment of the
run and not of the compile. Nor would a `CHECK-MLIR-NOT` line do, because it covers the whole
module, and the SeqDict functions in it hash keys of the same types.

-}

-- ENV: ECO_SEQDICT_VALIDATE=1
-- CHECK: trees: (50,1225)
-- CHECK: tuples: (10,45)
-- CHECK: records: (7,21)
-- CHECK: strings: (5,11)
-- CHECK: inAll: [0,30]
-- CHECK: sets: [True,True,True,True,True,True,True]
-- CHECK: absent: False

import SeqDict exposing (SeqDict)
import SeqSet
import System
import Task


{-| A key whose hash has to walk several objects.
-}
type Tree
    = Leaf Int
    | Node Tree Tree


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Returns `d` with `k` mapped to `v` if `k` was absent, and otherwise `d` itself: two hashes of
`k` in one function.
-}
probe : k -> Int -> SeqDict k Int -> SeqDict k Int
probe k v d =
    case SeqDict.get k d of
        Just _ ->
            d

        Nothing ->
            SeqDict.insert k v d


{-| Probes each key of `keys` in turn, with its index as the value, and returns the size and the sum
of the values. Each key keeps the index of its first occurrence.
-}
probeAll : List k -> ( Int, Int )
probeAll keys =
    let
        d =
            List.foldl (\( i, k ) acc -> probe k i acc) SeqDict.empty (List.indexedMap Tuple.pair keys)
    in
    ( SeqDict.size d, SeqDict.foldl (\_ v s -> s + v) 0 d )


{-| Returns whether `k` is in all three dictionaries: up to three hashes of `k` in one function.
-}
inAll : k -> SeqDict k Int -> SeqDict k Int -> SeqDict k Int -> Bool
inAll k d1 d2 d3 =
    SeqDict.member k d1 && SeqDict.member k d2 && SeqDict.member k d3


{-| Returns whether a set that `k` was just inserted into has it, which must be `True`: two hashes
of `k` in one function.
-}
addThenHas : comparable -> Bool
addThenHas k =
    SeqSet.member k (SeqSet.insert k SeqSet.empty)


{-| Returns a tree that differs for each `i`.
-}
tree : Int -> Tree
tree i =
    Node (Leaf i) (Node (Leaf (i * 2)) (Leaf 7))


{-| 3,000 characters, put before a number to make keys that differ only at the end.
-}
long : String
long =
    String.repeat 3000 "x"


{-| Logs one line for each group of checks.
-}
report : () -> ()
report () =
    let
        trees =
            List.map tree (List.range 0 49)

        -- 60 keys, 10 distinct (both parts follow i mod 10)
        tuples =
            List.map (\i -> ( long ++ String.fromInt (modBy 10 i), modBy 5 i )) (List.range 0 59)

        records =
            List.map (\i -> { name = long ++ String.fromInt (modBy 7 i), n = modBy 7 i }) (List.range 0 34)

        strings =
            [ "collisio", "klsygdlo", "fskwtmhm", "a", "collisio", "b", "fskwtmhm" ]

        subset m =
            List.foldl
                (\( i, k ) acc ->
                    if modBy m i == 0 then
                        SeqDict.insert k i acc

                    else
                        acc
                )
                SeqDict.empty
                (List.indexedMap Tuple.pair trees)

        d2 =
            subset 2

        d3 =
            subset 3

        d5 =
            subset 5

        _ =
            Debug.log "trees" (probeAll (trees ++ trees))

        _ =
            Debug.log "tuples" (probeAll tuples)

        _ =
            Debug.log "records" (probeAll records)

        _ =
            Debug.log "strings" (probeAll strings)

        _ =
            Debug.log "inAll"
                (List.filterMap
                    (\( i, k ) ->
                        if inAll k d2 d3 d5 then
                            Just i

                        else
                            Nothing
                    )
                    (List.indexedMap Tuple.pair trees)
                )

        _ =
            Debug.log "sets" (List.map addThenHas strings)

        _ =
            Debug.log "absent" (SeqSet.member "zzz" (SeqSet.insert "collisio" SeqSet.empty))
    in
    ()
