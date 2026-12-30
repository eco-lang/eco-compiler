module JsArrayEditTest exposing (main)

{-| Checks `unsafeInsert` and `removeIndex`, which eco adds to elm/core's JsArray kernel: natively
as `Elm_Kernel_JsArray_unsafeInsert` and `Elm_Kernel_JsArray_removeIndex`, in JavaScript by the
kernel override `JsArrayEdit.js`. The nodes of the tries behind SeqDict and Kv are `JsArray`s, and
adding or removing a key can insert into a node or remove from one. An edit at the wrong position
would lose or misplace keys.

Each dictionary is grown key by key to 600 keys, enough to fill the 32 slots of its root node, so
that inserts are meant to land at the front, in the middle and at the end of a node as the hash bits
fall. The full dictionary is then emptied in ascending and in descending key order, so that removals
are meant to hit every position, and the emptied one is refilled with the keys that 3 does not
divide. After every step the dictionary must agree with a plain `Dict`. Each phase prints one Bool.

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


{-| The number of keys.
-}
n : Int
n =
    600


{-| The keys of the full dictionary, which are also the keys `agrees` looks up.
-}
keys : List Int
keys =
    List.range 1 n


{-| The operations of a dictionary type `d`, so that one walk checks both SeqDict and Kv.
-}
type alias Api d =
    { empty : d
    , insert : Int -> Int -> d -> d
    , remove : Int -> d -> d
    , get : Int -> d -> Maybe Int
    , size : d -> Int
    }


{-| SeqDict's operations.
-}
seqDictApi : Api (SeqDict Int Int)
seqDictApi =
    { empty = SeqDict.empty, insert = SeqDict.insert, remove = SeqDict.remove, get = SeqDict.get, size = SeqDict.size }


{-| Kv's operations.
-}
kvApi : Api (Kv Int Int)
kvApi =
    { empty = Kv.empty, insert = Kv.insert, remove = Kv.remove, get = Kv.get, size = Kv.size }


{-| Returns whether `d` holds the entries of `model`: it has the same size, and `get` gives the same
answer for every key in `keys`.
-}
agrees : Api d -> d -> Dict.Dict Int Int -> Bool
agrees api d model =
    api.size d == Dict.size model && List.all (\k -> api.get k d == Dict.get k model) keys


{-| Applies `step` to each key in turn, checking agreement after every step. Returns the final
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


{-| Runs the four phases on one dictionary type, and logs each under `name`.
-}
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
