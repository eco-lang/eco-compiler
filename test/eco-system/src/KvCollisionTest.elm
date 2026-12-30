module KvCollisionTest exposing (main)

{-| Checks Kv with keys whose hashes are equal in full. Such keys share a _collision node_ of the
trie, which ordinary keys rarely reach, so a fault in it could lose or duplicate entries unnoticed.

The keys are those of SeqDictCollisionTest. By eco's native hash, the groups that collide are three
Strings built to share a hash, lists equal in their first 256 items, and values that differ only
below nesting depth 16. By the JavaScript hash they include Floats with the same integer part, and
the same deep nesting. All groups run on every backend. Each is mixed with 2,000 Int keys, so that
collision nodes are pushed below branches that other keys share, and are hoisted again when those
keys go.

The Bools of a group check, in order:

  - every key is found with its value;
  - replacing the value of the first colliding key works, and leaves the size unchanged;
  - removing the colliding keys one by one, down to none, takes each away and counts the size down;
  - the Int keys are all still there after that;
  - removing all the Int keys instead leaves the colliding ones;
  - a fold visits as many entries as there are keys, and their values have the right sum.

-}

-- CHECK: strings: [True,True,True,True,True,True]
-- CHECK: lists: [True,True,True,True,True,True]
-- CHECK: deep: [True,True,True,True,True,True]
-- CHECK: floats: [True,True,True,True,True,True]

import Kv exposing (Kv)
import System
import Task


{-| A chain of constructors, for values that differ only at the bottom.
-}
type Nest
    = Bottom Int
    | Wrap Nest


{-| Wraps `leaf` in `depth` constructors.
-}
nest : Int -> Int -> Nest
nest depth leaf =
    if depth <= 0 then
        Bottom leaf

    else
        Wrap (nest (depth - 1) leaf)


{-| A key of the mixed dictionary: one of the colliding group, or an Int.
-}
type Key a
    = Colliding a
    | Plain Int


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Runs the checks for one group of colliding keys, and returns one Bool for each.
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
            Kv.fromList (List.indexedMap (\i k -> ( k, i )) keys)

        firstColl =
            List.head coll

        replaced =
            case firstColl of
                Just k ->
                    Kv.insert k -1 d

                Nothing ->
                    d

        removeAll ks dict =
            List.foldl Kv.remove dict ks

        noPlain =
            removeAll plain d

        oneByOne =
            List.foldl
                (\k ( dict, ok ) ->
                    let
                        next =
                            Kv.remove k dict
                    in
                    ( next, ok && Kv.get k next == Nothing && Kv.size next == Kv.size dict - 1 )
                )
                ( d, True )
                coll

        indexSum =
            Kv.foldUnordered (\_ i ( n, s ) -> ( n + 1, s + i )) ( 0, 0 ) d
    in
    [ List.all (\( i, k ) -> Kv.get k d == Just i) (List.indexedMap Tuple.pair keys)
    , Maybe.andThen (\k -> Kv.get k replaced) firstColl == Just -1 && Kv.size replaced == Kv.size d
    , Tuple.second oneByOne
    , Kv.size (Tuple.first oneByOne) == 2000 && List.all (\k -> Kv.member k (Tuple.first oneByOne)) plain
    , Kv.size noPlain == List.length coll && List.all (\k -> Kv.member k noPlain) coll
    , indexSum == ( List.length keys, List.sum (List.range 0 (List.length keys - 1)) )
    ]


{-| Runs the four groups and logs one line for each.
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
