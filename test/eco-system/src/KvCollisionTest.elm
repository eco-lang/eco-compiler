module KvCollisionTest exposing (main)

{-| Kv with keys whose hashes collide in full, on either backend (the key sets of
SeqDictCollisionTest): natively, three Strings built to share a hash, lists equal in their first 256
items, and values that differ only below nesting depth 16; on JS, Floats with the same integer part
and the same deep nesting. Each group is mixed with 2,000 Int keys, so that collision nodes are
pushed below branches that other keys share and are hoisted again when those keys go. For each group
the checks are: every key found; replacing a value inside a collision, with the size unchanged;
removing collision keys one by one down to none, the size counting down; removing all the Int keys
first; and a fold that visits every entry once.

-}

-- CHECK: strings: [True,True,True,True,True,True]
-- CHECK: lists: [True,True,True,True,True,True]
-- CHECK: deep: [True,True,True,True,True,True]
-- CHECK: floats: [True,True,True,True,True,True]

import Kv exposing (Kv)
import System
import Task


type Nest
    = Bottom Int
    | Wrap Nest


nest : Int -> Int -> Nest
nest depth leaf =
    if depth <= 0 then
        Bottom leaf

    else
        Wrap (nest (depth - 1) leaf)


type Key a
    = Colliding a
    | Plain Int


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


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
