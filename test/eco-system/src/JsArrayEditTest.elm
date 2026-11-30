module JsArrayEditTest exposing (main)

{-| SeqDict's and Kv's trie nodes are elm/core `JsArray`s, and adding or removing a key inserts into
or removes from one with `unsafeInsert` and `removeIndex`, eco's additions to elm/core's JsArray
kernel (plans/retire-jsarray2.md): `Elm_Kernel_JsArray_unsafeInsert`/`removeIndex` natively, the
kernel override `JsArrayEdit.js` in JavaScript.

Each dictionary is grown key by key until its root node is full (32 slots, so inserts land at the
front, in the middle and at the end of a node as the hash bits fall), then emptied in two different
orders (so removals hit every position), then refilled. After every step the dictionary must hold
exactly the keys it should; the checks compare with a plain `Dict` and print one Bool per phase.

-}

-- CHECK: seqDictGrow: True
-- CHECK: seqDictShrinkAscending: True
-- CHECK: seqDictShrinkDescending: True
-- CHECK: seqDictRefill: True
-- CHECK: kvGrow: True
-- CHECK: kvShrinkAscending: True
-- CHECK: kvShrinkDescending: True
-- CHECK: kvRefill: True

import Dict
import Kv exposing (Kv)
import SeqDict exposing (SeqDict)
import System
import Task


n : Int
n =
    600


keys : List Int
keys =
    List.range 1 n


{-| A dictionary API, so that one walk checks both SeqDict and Kv.
-}
type alias Api d =
    { empty : d
    , insert : Int -> Int -> d -> d
    , remove : Int -> d -> d
    , get : Int -> d -> Maybe Int
    , size : d -> Int
    }


seqDictApi : Api (SeqDict Int Int)
seqDictApi =
    { empty = SeqDict.empty, insert = SeqDict.insert, remove = SeqDict.remove, get = SeqDict.get, size = SeqDict.size }


kvApi : Api (Kv Int Int)
kvApi =
    { empty = Kv.empty, insert = Kv.insert, remove = Kv.remove, get = Kv.get, size = Kv.size }


{-| Whether `d` holds exactly the entries of the model: the same size, and every key 1..n present
with its value exactly when the model has it.
-}
agrees : Api d -> d -> Dict.Dict Int Int -> Bool
agrees api d model =
    api.size d == Dict.size model && List.all (\k -> api.get k d == Dict.get k model) keys


{-| Applies `step` to each key in turn, checking agreement after every step; returns the final
dictionary and model, and whether every step agreed.
-}
walk : Api d -> (Int -> ( d, Dict.Dict Int Int ) -> ( d, Dict.Dict Int Int )) -> List Int -> ( d, Dict.Dict Int Int ) -> ( ( d, Dict.Dict Int Int ), Bool )
walk api step ks start =
    List.foldl
        (\k ( state, ok ) ->
            let
                next =
                    step k state
            in
            ( next, ok && agrees api (Tuple.first next) (Tuple.second next) )
        )
        ( start, True )
        ks


run : String -> Api d -> ()
run name api =
    let
        add k ( d, m ) =
            ( api.insert k (k * 3) d, Dict.insert k (k * 3) m )

        del k ( d, m ) =
            ( api.remove k d, Dict.remove k m )

        ( full, grew ) =
            walk api add keys ( api.empty, Dict.empty )

        _ =
            Debug.log (name ++ "Grow") grew

        ( _, shrankAsc ) =
            walk api del keys full

        _ =
            Debug.log (name ++ "ShrinkAscending") shrankAsc

        ( emptied, shrankDesc ) =
            walk api del (List.reverse keys) full

        _ =
            Debug.log (name ++ "ShrinkDescending") shrankDesc

        ( _, refilled ) =
            walk api add (List.filter (\k -> modBy 3 k /= 0) keys) emptied

        _ =
            Debug.log (name ++ "Refill") refilled
    in
    ()


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\_ ->
            let
                _ =
                    run "seqDict" seqDictApi

                _ =
                    run "kv" kvApi
            in
            Task.succeed ()
        )
