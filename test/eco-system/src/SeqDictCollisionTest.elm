module SeqDictCollisionTest exposing (main)

{-| A SeqDict finds a key by its hash, and `==` must settle which of several keys with one hash is
meant. Such keys are kept together in a collision node, which ordinary keys rarely reach, so a fault
there could go unnoticed.

Each group has three keys. Which groups collide depends on the backend's hash:

  - `strings`: natively, three Strings built to share a hash (HashIdentityTest checks that they do).
  - `lists`: lists equal in their first 256 items, where the hash stops reading.
  - `deep`: values that differ only below nesting depth 16, where the hash stops too.
  - `floats`: on JavaScript, Floats with the same integer part.

The three keys are mixed with 2,000 Int keys, so that a collision node is pushed below branches it
shares with other keys and moves up again when those keys go. `group` says what is checked.

-}

-- ENV: ECO_SEQDICT_VALIDATE=1
-- CHECK: strings: [True,True,True,True,True,True,True]
-- CHECK: lists: [True,True,True,True,True,True,True]
-- CHECK: deep: [True,True,True,True,True,True,True]
-- CHECK: floats: [True,True,True,True,True,True,True]

import SeqDict exposing (SeqDict)
import System
import Task


{-| A tower of `Wrap`s over an Int, for two values that differ only at the bottom.
-}
type Nest
    = Bottom Int
    | Wrap Nest


{-| Returns `leaf` under `depth` wrappers.
-}
nest : Int -> Int -> Nest
nest depth leaf =
    if depth <= 0 then
        Bottom leaf

    else
        Wrap (nest (depth - 1) leaf)


{-| A key of either kind: one of the colliding values, or one of the 2,000 Ints around them.
-}
type Key a
    = Colliding a
    | Plain Int


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Returns the results of the checks for one group of colliding keys. In order:

  - every key is found with its value;
  - inserting a present colliding key replaces its value,
  - and leaves the order of the keys as it was;
  - as the colliding keys are removed one at a time, each is gone and the size drops by one,
  - and the Int keys are left in order;
  - with all the Int keys removed instead, the colliding ones are left, in order and found,
  - and the SeqDict equals one built from them alone.

-}
group : List a -> List Bool
group colliding =
    let
        plain =
            List.map Plain (List.range 0 1999)

        coll =
            List.map Colliding colliding

        keys =
            List.take 1000 plain ++ coll ++ List.drop 1000 plain

        d =
            SeqDict.fromList (List.indexedMap (\i k -> ( k, i )) keys)

        firstColl =
            List.head coll

        replaced =
            case firstColl of
                Just k ->
                    SeqDict.insert k -1 d

                Nothing ->
                    d

        removeAll ks dict =
            List.foldl SeqDict.remove dict ks

        noPlain =
            removeAll plain d

        oneByOne =
            List.foldl
                (\k ( dict, ok ) ->
                    let
                        next =
                            SeqDict.remove k dict
                    in
                    ( next, ok && SeqDict.get k next == Nothing && SeqDict.size next == SeqDict.size dict - 1 )
                )
                ( d, True )
                coll
    in
    [ List.all (\( i, k ) -> SeqDict.get k d == Just i) (List.indexedMap Tuple.pair keys)
    , Maybe.andThen (\k -> SeqDict.get k replaced) firstColl == Just -1
    , SeqDict.keys replaced == keys
    , Tuple.second oneByOne
    , SeqDict.keys (Tuple.first oneByOne) == plain
    , SeqDict.keys noPlain == coll && List.all (\k -> SeqDict.member k noPlain) coll
    , noPlain == SeqDict.fromList (List.filter (\( k, _ ) -> List.member k coll) (List.indexedMap (\i k -> ( k, i )) keys))
    ]


{-| Logs one line for each group of checks.
-}
report : () -> ()
report () =
    let
        _ =
            Debug.log "strings" (group [ "collisio", "klsygdlo", "fskwtmhm" ])

        _ =
            Debug.log "lists" (group [ List.repeat 256 7 ++ [ 1 ], List.repeat 256 7 ++ [ 2 ], List.repeat 256 7 ++ [ 3 ] ])

        _ =
            Debug.log "deep" (group [ nest 20 1, nest 20 2, nest 20 3 ])

        _ =
            Debug.log "floats" (group [ 1.25, 1.5, 1.75 ])
    in
    ()
