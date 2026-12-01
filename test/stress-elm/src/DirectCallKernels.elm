module DirectCallKernels exposing (main)

{-| The kernels that call one closure many times through a `DirectCall` (plans/direct-call-more-kernels.md):
`String.map`/`filter`/`any`/`all`, `Array.initialize`/`map`/`indexedMap`, `List.sortWith`/`sortBy`,
`List.map2`/`map3`/`map5`, and `Json.Decode` `map2`/`andThen` under `list`, `array` and `dict` (whose
hoisting the plan measured and dropped; kept as a check of the general path), each given a callback that allocates on every call (a String, a list or a record), so that minor
collections run inside the kernels' loops under the stress heap configuration. Every result is
compared with one computed without the kernel under test.

-}

-- CHECK: DirectCallKernels: True

import Array
import Dict
import Json.Decode as D
import StressHarness exposing (StressFlags)
import Task


type alias Rec =
    { key : Int, label : String }


{-| An allocation of its own per call: the decimal digits of `n`.
-}
digits : Int -> String
digits n =
    String.fromInt n


strings : Int -> Bool
strings size =
    let
        text =
            String.repeat size "ab1"

        upper =
            String.map
                (\c ->
                    if String.length (String.fromChar c ++ "x") == 2 && c == 'a' then
                        'A'

                    else
                        c
                )
                text

        kept =
            String.filter (\c -> List.length (List.repeat 3 c) == 3 && c /= '1') text
    in
    (upper == String.repeat size "Ab1")
        && (kept == String.repeat size "ab")
        && String.all (\c -> String.length (String.cons c "") == 1) text
        && not (String.any (\c -> String.fromChar c == "z") text)


arrays : Int -> Bool
arrays size =
    let
        recs =
            Array.initialize size (\i -> { key = i, label = digits i })

        mapped =
            Array.map (\r -> { r | label = r.label ++ "!" }) recs

        indexed =
            Array.indexedMap (\i r -> String.length r.label + i) mapped

        want =
            List.map (\i -> String.length (digits i) + 1 + i) (List.range 0 (size - 1))
    in
    (Array.toList indexed == want)
        && (Array.toList (Array.map .key recs) == List.range 0 (size - 1))


sorts : Int -> Bool
sorts size =
    let
        recs =
            List.map (\i -> { key = modBy size (i * 7919 + 13), label = digits i }) (List.range 0 (size - 1))

        byWith =
            List.sortWith (\a b -> compare (digits a.key |> String.length, a.key) (digits b.key |> String.length, b.key)) recs

        byKey =
            List.sortBy (\r -> digits r.key |> String.length |> (\l -> l * size + r.key)) recs

        byLabel =
            List.sortBy (\r -> r.label ++ "") recs
    in
    (List.map .key byWith == List.range 0 (size - 1))
        && (List.map .key byKey == List.range 0 (size - 1))
        && (List.map .label byLabel == List.sort (List.map .label recs))


mapNs : Int -> Bool
mapNs size =
    let
        xs =
            List.range 0 (size - 1)

        two =
            List.map2 (\a b -> digits a ++ digits b) xs xs

        three =
            List.map3 (\a b c -> { key = a + b + c, label = digits a }) xs xs xs

        five =
            List.map5 (\a b c d e -> [ a, b, c, d, e ]) xs xs xs xs xs
    in
    (two == List.map (\a -> digits a ++ digits a) xs)
        && (List.map .key three == List.map (\a -> 3 * a) xs)
        && (List.map List.sum five == List.map (\a -> 5 * a) xs)


json : Int -> Bool
json size =
    let
        objects =
            "[" ++ String.join "," (List.map (\i -> "{\"k\":" ++ String.fromInt i ++ ",\"s\":\"" ++ digits i ++ "\"}") (List.range 0 (size - 1))) ++ "]"

        obj =
            "{" ++ String.join "," (List.map (\i -> "\"" ++ digits i ++ "\":" ++ String.fromInt i) (List.range 0 (size - 1))) ++ "}"

        rec =
            D.map2 Rec (D.field "k" D.int) (D.field "s" D.string)

        viaAndThen =
            D.field "k" D.int |> D.andThen (\k -> D.succeed (digits k))

        wantRecs =
            List.map (\i -> { key = i, label = digits i }) (List.range 0 (size - 1))
    in
    (D.decodeString (D.list rec) objects == Ok wantRecs)
        && (D.decodeString (D.array rec) objects |> Result.map Array.toList) == Ok wantRecs
        && (D.decodeString (D.list viaAndThen) objects == Ok (List.map digits (List.range 0 (size - 1))))
        && (D.decodeString (D.dict (D.map (\v -> digits v ++ "") D.int)) obj
                == Ok (Dict.fromList (List.map (\i -> ( digits i, digits i )) (List.range 0 (size - 1))))
           )


cycle : Int -> Bool
cycle size =
    strings size && arrays size && sorts size && mapNs size && json size


run : StressFlags -> Task.Task Never Bool
run flags =
    StressHarness.loopWhile flags
        flags.numLoops
        (\_ -> Task.succeed (cycle flags.maxSize))


main : Program StressFlags StressHarness.Model StressHarness.Msg
main =
    StressHarness.taskProgram
        { label = "DirectCallKernels"
        , run = run
        }
