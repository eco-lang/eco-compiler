module KvRandomizedTest exposing (main)

{-| A Kv built by 4,000 pseudo-random inserts, updates and removes, with keys of several kinds (Ints,
Strings, tuples, records, lists, constructors), agrees with a `Dict` model at every step: `get` of the
key touched, `member`, `size`, and every 200 steps the full contents through `foldUnordered` (sorted before
comparing, since `foldUnordered` visits in no particular order), `map`, and removal of everything down to empty.

-}

-- CHECK: KvRandomized: "PASS"

import Dict exposing (Dict)
import Kv exposing (Kv)
import System
import Task


type Key
    = KInt Int
    | KStr String
    | KPair ( Int, String )
    | KRec { a : Int, b : List Int }
    | KCtor (Maybe Int)


{-| A comparable stand-in for each key, for the model.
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


next : Int -> Int
next r =
    modBy 2147483647 (r * 48271)


type alias State =
    { kv : Kv Key Int, model : Dict String ( Key, Int ), errors : List String }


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


errs2Map : Kv Key Int -> Dict String ( Key, Int ) -> Int -> List String -> List String
errs2Map kv model i errs =
    if modBy 500 i == 0 && contents (Kv.map (\_ v -> v * 2) kv) /= List.sort (List.map (\( _, ( k, v ) ) -> ( keyName k, v * 2 )) (Dict.toList model)) then
        ("map at step " ++ String.fromInt i) :: errs

    else
        errs


keyName : Key -> String
keyName k =
    Debug.toString k


contents : Kv Key Int -> List ( String, Int )
contents kv =
    List.sort (Kv.foldUnordered (\k v acc -> ( keyName k, v ) :: acc) [] kv)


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
