module SeqDictMapTest exposing (main)

{-| `SeqDict.map` copies the hash trie with a kernel function (`SeqDictTrie.remap`) instead of
inserting each key again. The trie and the insertion-order array must share each entry in the copy
as they did before; if they came apart, a lookup and `toList` would disagree.

The dictionaries are 20,000 Int keys with every seventh removed (a deep trie over an array with
gaps), three colliding keys among 2,000 Ints (collision nodes below branches that other keys share),
none, one entry, and the result of another `map`. The colliding keys are Strings that share a hash
natively, as in SeqDictCollisionTest, and Floats with the same integer part, which share one on
JavaScript. The function changes the type of the values (Int to String, Float or a record) or keeps
it (Int to Int, String to String).

`check` lists what is checked for each. With `ECO_SEQDICT_VALIDATE=1` the native `==` also checks
the structure of its two operands, here the mapped dictionary and the fresh one, and aborts if the
trie and the array do not share each entry. The results of the later insert and remove are compared
as lists, so they are not validated.

-}

-- ENV: ECO_SEQDICT_VALIDATE=1
-- CHECK: deep: [True,True,True,True,True]
-- CHECK: deepUnboxed: [True,True,True,True,True]
-- CHECK: deepFloat: [True,True,True,True,True]
-- CHECK: deepRecord: [True,True,True,True,True]
-- CHECK: strings: [True,True,True,True,True]
-- CHECK: floats: [True,True,True,True,True]
-- CHECK: empty: [True,True,True,True,True]
-- CHECK: one: [True,True,True,True,True]
-- CHECK: twice: [True,True,True,True,True]

import SeqDict exposing (SeqDict)
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Returns the results of the checks on `mapped`, which is `SeqDict.map f d`. In order:

  - its entries are `expected`, which is `List.map` of `f` over `toList d`;
  - every key is found with its new value, and the size is right;
  - it equals `fresh`, which is `SeqDict.fromList expected`;
  - inserting `extraKey` with `extraValue` gives the same entries as on `fresh`;
  - so does removing `firstKey`, the first key of `d`.

The call sites build `mapped`, `expected` and `fresh`, so that no let-bound value of this
polymorphic function is specialized at two types. LetValueSpecializedAtTwoTypesTest in test/elm
covers that shape.

-}
check : SeqDict k b -> List ( k, b ) -> SeqDict k b -> k -> b -> Maybe k -> List Bool
check mapped expected fresh extraKey extraValue firstKey =
    let
        removeFirst dict =
            case firstKey of
                Just k ->
                    SeqDict.remove k dict

                Nothing ->
                    dict
    in
    [ SeqDict.toList mapped == expected
    , List.all (\( k, v ) -> SeqDict.get k mapped == Just v) expected && SeqDict.size mapped == List.length expected
    , mapped == fresh
    , SeqDict.toList (SeqDict.insert extraKey extraValue mapped) == SeqDict.toList (SeqDict.insert extraKey extraValue fresh)
    , SeqDict.toList (removeFirst mapped) == SeqDict.toList (removeFirst fresh)
    ]


{-| A SeqDict with no entries, at the type of the other Int dictionaries.
-}
emptyInts : SeqDict Int Int
emptyInts =
    SeqDict.empty


{-| The keys 0 to 19,999, each mapped to three times itself, with the multiples of 7 removed. Too
few are removed for the array to be compacted, so the gaps stay.
-}
withHoles : SeqDict Int Int
withHoles =
    List.foldl
        (\k d ->
            if modBy 7 k == 0 then
                SeqDict.remove k d

            else
                d
        )
        (SeqDict.fromList (List.map (\k -> ( k, 3 * k )) (List.range 0 19999)))
        (List.range 0 19999)


{-| Returns a SeqDict of 2,000 `Ok` Ints with the keys `coll`, as `Err`s, in the middle, each key
mapped to its position.
-}
colliding : List comparable -> SeqDict (Result comparable Int) Int
colliding coll =
    let
        plain =
            List.map Ok (List.range 0 1999)

        keys =
            List.take 1000 plain ++ List.map Err coll ++ List.drop 1000 plain
    in
    SeqDict.fromList (List.indexedMap (\i k -> ( k, i )) keys)


{-| Logs one line for each group of checks.
-}
report : () -> ()
report () =
    let
        _ =
            let
                d =
                    withHoles

                f =
                    (\k v -> String.fromInt (k + v))

                expected =
                    List.map (\( key, value ) -> ( key, f key value )) (SeqDict.toList d)
            in
            Debug.log "deep" (check (SeqDict.map f d) expected (SeqDict.fromList expected) -1 "new" (List.head (SeqDict.keys d)))

        _ =
            let
                d =
                    withHoles

                f =
                    (\k v -> k * 1000 + v)

                expected =
                    List.map (\( key, value ) -> ( key, f key value )) (SeqDict.toList d)
            in
            Debug.log "deepUnboxed" (check (SeqDict.map f d) expected (SeqDict.fromList expected) -1 5 (List.head (SeqDict.keys d)))

        _ =
            let
                d =
                    withHoles

                f =
                    (\_ v -> toFloat v / 2)

                expected =
                    List.map (\( key, value ) -> ( key, f key value )) (SeqDict.toList d)
            in
            Debug.log "deepFloat" (check (SeqDict.map f d) expected (SeqDict.fromList expected) -1 0.5 (List.head (SeqDict.keys d)))

        _ =
            let
                d =
                    withHoles

                f =
                    (\k v -> { key = k, twice = 2 * v })

                expected =
                    List.map (\( key, value ) -> ( key, f key value )) (SeqDict.toList d)
            in
            Debug.log "deepRecord" (check (SeqDict.map f d) expected (SeqDict.fromList expected) -1 { key = 0, twice = 0 } (List.head (SeqDict.keys d)))

        _ =
            let
                d =
                    (colliding [ "collisio", "klsygdlo", "fskwtmhm" ])

                f =
                    (\_ v -> v + 1)

                expected =
                    List.map (\( key, value ) -> ( key, f key value )) (SeqDict.toList d)
            in
            Debug.log "strings" (check (SeqDict.map f d) expected (SeqDict.fromList expected) (Ok -5) 0 (List.head (SeqDict.keys d)))

        _ =
            let
                d =
                    (colliding [ 1.25, 1.5, 1.75 ])

                f =
                    (\_ v -> v + 1)

                expected =
                    List.map (\( key, value ) -> ( key, f key value )) (SeqDict.toList d)
            in
            Debug.log "floats" (check (SeqDict.map f d) expected (SeqDict.fromList expected) (Ok -5) 0 (List.head (SeqDict.keys d)))

        _ =
            let
                d =
                    emptyInts

                f =
                    (\_ v -> v + 1)

                expected =
                    List.map (\( key, value ) -> ( key, f key value )) (SeqDict.toList d)
            in
            Debug.log "empty" (check (SeqDict.map f d) expected (SeqDict.fromList expected) 1 1 (List.head (SeqDict.keys d)))

        _ =
            let
                d =
                    (SeqDict.singleton 1 1)

                f =
                    (\_ v -> v + 1)

                expected =
                    List.map (\( key, value ) -> ( key, f key value )) (SeqDict.toList d)
            in
            Debug.log "one" (check (SeqDict.map f d) expected (SeqDict.fromList expected) 2 2 (List.head (SeqDict.keys d)))

        _ =
            let
                d =
                    (SeqDict.map (\_ v -> String.fromInt v) withHoles)

                f =
                    (\_ v -> v ++ "!")

                expected =
                    List.map (\( key, value ) -> ( key, f key value )) (SeqDict.toList d)
            in
            Debug.log "twice" (check (SeqDict.map f d) expected (SeqDict.fromList expected) -1 "x" (List.head (SeqDict.keys d)))
    in
    ()
