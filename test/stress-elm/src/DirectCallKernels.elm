module DirectCallKernels exposing (main)

{-| Some kernels call one closure many times, once per element, through the runtime's `DirectCall`,
which works out how to call the closure once and keeps its arguments as garbage collection roots. A
value left out of those roots would go stale when a collection runs in the middle of the loop, which
an ordinary run seldom hits.

The program calls `String.map`, `filter`, `any` and `all`; `Array.initialize`, `map` and
`indexedMap`; `List.sortWith`, `sortBy`, `map2`, `map3` and `map5`; and decoders with
`Json.Decode.map`, `map2` and `andThen` under `list`, `array` and `dict`. The JSON decoders do not
use `DirectCall`, which gains them too little because walking the JSON takes most of the time: they
are here to check the general way of applying a closure. Most of the
callbacks allocate on each call (a String, a list or a record), so that minor collections run inside
the loops under the stress heap configuration. Where the compiler knows the callback it can put a
loop of its own in place of a kernel call, and the same results then check that loop.

The results are compared with values computed another way. The exception is the sort by label, which
is compared with `List.sort`, itself a `sortBy`.

-}

-- CHECK: DirectCallKernels: True

import Array
import Dict
import Json.Decode as D
import StressHarness exposing (StressFlags)
import Task


{-| A record with a raw and a boxed field, built by callbacks.
-}
type alias Rec =
    { key : Int, label : String }


{-| Returns the decimal digits of `n`, which callbacks use to allocate a String on each call.
-}
digits : Int -> String
digits n =
    String.fromInt n


{-| Checks the four `String` functions on a text of `size` repeats of "ab1".
-}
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


{-| Checks the three `Array` functions on `size` records.
-}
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


{-| Checks `sortWith` and `sortBy` on `size` records. The keys are expected to be a rearrangement of
0 to `size - 1`, which holds when `size` has no factor in common with 7919.
-}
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


{-| Checks `map2`, `map3` and `map5` on `size` elements, each list being the same one.
-}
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


{-| Checks decoders whose callbacks run once per element, on an array of `size` objects and on an
object of `size` fields.
-}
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


{-| Runs the five checks at one size.
-}
cycle : Int -> Bool
cycle size =
    strings size && arrays size && sorts size && mapNs size && json size


{-| Repeats the checks at `flags.maxSize`, as often as `flags` ask for.
-}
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
