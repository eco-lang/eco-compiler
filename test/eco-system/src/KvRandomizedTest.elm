module KvRandomizedTest exposing (main)

{-| Checks Kv against a `Dict` model through 4,000 pseudo-random inserts, updates and removes, so
that a fault that needs an unusual sequence of operations is not missed. The sequence is the same in
every run. The keys are Ints, Strings, tuples, records with a list, and constructors, at most 300
different ones in all, so that operations often meet a key that is present.

After every step `get` and `member` of the key touched and `size` must agree with the model. Every
200 steps the full contents must agree, read through `foldUnordered` and sorted before comparing,
since it visits in no particular order. Every 500 steps the contents after a `map` must agree. At
the end, removing every key of the model must leave an empty Kv.

The program prints `PASS`, or up to 20 of the disagreements.

-}

-- CHECK: KvRandomized: "PASS"

import Dict exposing (Dict)
import Kv exposing (Kv)
import System
import Task


{-| The keys, one constructor for each kind of value.
-}
type Key
    = KInt Int
    | KStr String
    | KPair ( Int, String )
    | KRec { a : Int, b : List Int }
    | KCtor (Maybe Int)


{-| Returns the key that the number `r` selects, with a String that stands for it in the model,
whose keys must be comparable.
-}
keyOf : Int -> ( Key, String )
keyOf r =
    let
        n =
            modBy 300 r
    in
    case modBy 5 r of
        0 ->
            ( KInt n, "i" ++ String.fromInt n )

        1 ->
            ( KStr ("s" ++ String.fromInt n), "s" ++ String.fromInt n )

        2 ->
            ( KPair ( n, String.fromInt (n * 7) ), "p" ++ String.fromInt n )

        3 ->
            ( KRec { a = n, b = List.range 0 (modBy 4 n) }, "r" ++ String.fromInt n )

        _ ->
            ( KCtor (Just n), "c" ++ String.fromInt n )


{-| Returns the number after `r` in a linear congruential sequence.
-}
next : Int -> Int
next r =
    modBy 2147483647 (r * 48271)


{-| The Kv, the model it must agree with, and the disagreements so far, newest first.
-}
type alias State =
    { kv : Kv Key Int, model : Dict String ( Key, Int ), errors : List String }


{-| Applies one operation, chosen by the random state `r0`, to the Kv and the model, and compares
them. Half of the operations are meant to be inserts, 3 in 10 removes, and the rest updates that
change only a key that is present.
-}
step : Int -> ( Int, State ) -> ( Int, State )
step i ( r0, st ) =
    let
        r1 =
            next r0

        r2 =
            next r1

        ( key, mkey ) =
            keyOf (r1 // 7)

        op =
            modBy 10 r2

        ( kv1, model1 ) =
            if op < 5 then
                ( Kv.insert key i st.kv, Dict.insert mkey ( key, i ) st.model )

            else if op < 8 then
                ( Kv.remove key st.kv, Dict.remove mkey st.model )

            else
                ( Kv.update key (Maybe.map (\v -> v + 1)) st.kv
                , Dict.update mkey (Maybe.map (\( k, v ) -> ( k, v + 1 ))) st.model
                )

        expected =
            Maybe.map Tuple.second (Dict.get mkey model1)

        errs1 =
            if Kv.get key kv1 /= expected || Kv.member key kv1 /= (expected /= Nothing) || Kv.size kv1 /= Dict.size model1 then
                ("step " ++ String.fromInt i ++ " op " ++ String.fromInt op ++ " key " ++ mkey) :: st.errors

            else
                st.errors

        errs2 =
            if modBy 200 i == 0 && contents kv1 /= List.sort (List.map (\( _, ( k, v ) ) -> ( keyName k, v )) (Dict.toList model1)) then
                ("contents at step " ++ String.fromInt i) :: errs1

            else
                errs2Map kv1 model1 i errs1
    in
    ( r2, { kv = kv1, model = model1, errors = errs2 } )


{-| Adds an error to `errs` when `i` is a multiple of 500 and a `map` over `kv` disagrees with the
model.
-}
errs2Map : Kv Key Int -> Dict String ( Key, Int ) -> Int -> List String -> List String
errs2Map kv model i errs =
    if modBy 500 i == 0 && contents (Kv.map (\_ v -> v * 2) kv) /= List.sort (List.map (\( _, ( k, v ) ) -> ( keyName k, v * 2 )) (Dict.toList model)) then
        ("map at step " ++ String.fromInt i) :: errs

    else
        errs


{-| Returns the text of a key, so that entries can be sorted.
-}
keyName : Key -> String
keyName k =
    Debug.toString k


{-| Returns the entries of `kv`, sorted, with their keys as text.
-}
contents : Kv Key Int -> List ( String, Int )
contents kv =
    List.sort (Kv.foldUnordered (\k v acc -> ( keyName k, v ) :: acc) [] kv)


{-| Runs all the steps and then removes every key, and returns the disagreements in order.
-}
run : () -> List String
run () =
    let
        ( _, final ) =
            List.foldl step ( 12345, { kv = Kv.empty, model = Dict.empty, errors = [] } ) (List.range 1 4000)

        drained =
            Dict.foldl (\_ ( k, _ ) acc -> Kv.remove k acc) final.kv final.model

        drainErrors =
            if Kv.size drained /= 0 || not (Kv.isEmpty drained) || contents drained /= [] then
                [ "drain" ]

            else
                []
    in
    List.reverse final.errors ++ drainErrors


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Logs the result.
-}
report : () -> ()
report () =
    let
        _ =
            case run () of
                [] ->
                    Debug.log "KvRandomized" "PASS"

                errors ->
                    Debug.log "KvRandomized" (String.join "\n" (List.take 20 errors))
    in
    ()
