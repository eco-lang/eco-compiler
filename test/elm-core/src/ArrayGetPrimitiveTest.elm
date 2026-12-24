module ArrayGetPrimitiveTest exposing (main)

{-| `Array.get` reads its element with an inline load of the raw slot when the element is an `Int`,
`Float` or `Char`. That is sound only because each function that builds an array stores such
elements raw. This program reads arrays of those types, and of `String` and functions, built by
`fromList`, `initialize`, `repeat`, `push`, `set`, `append` and `slice`. `intLength` checks
`Array.length`.

An `Array` holds its elements in a tree of leaves of 32 and a tail with the last ones. Most of the
arrays have about 40 elements, so an index below 32 is read from the tree and one like 35 from the
tail. `ints` has 100, and index 35 is in its second leaf. Several lines also read out of range.

Reading a function from an array is meant to take the ordinary path instead of the inline load,
because the result of the call is itself a function.

-}

-- CHECK: ints: [Just 5,Just 35,Just 99,Nothing,Nothing]
-- CHECK: intLength: 100
-- CHECK: floats: [Just 2.5,Just 17.5,Nothing]
-- CHECK: chars: [Just 'b',Just 'z',Nothing]
-- CHECK: strings: [Just "s3",Just "s35",Nothing]
-- CHECK: pushed: [Just 40,Just 41]
-- CHECK: setGet: [Just 1000,Just 36,Just 2000]
-- CHECK: appended: [Just 1,Just 34,Just 104]
-- CHECK: sliced: [Just 10,Just 45,Nothing]
-- CHECK: repeated: [Just 7,Just 7]
-- CHECK: functions: [Just 6,Just 41,Nothing]

import Array exposing (Array)
import Html exposing (text)


{-| Returns `Array.get` of `arr` at each of the `indices`.
-}
gets : List Int -> Array a -> List (Maybe a)
gets indices arr =
    List.map (\i -> Array.get i arr) indices


main =
    let
        ints =
            Array.initialize 100 identity

        floats =
            Array.fromList (List.map (\i -> toFloat i / 2) (List.range 0 40))

        chars =
            Array.fromList (String.toList "abcdefghijklmnopqrstuvwxyzzzzzzzzzzzzzzzz")

        strings =
            Array.initialize 40 (\i -> "s" ++ String.fromInt i)

        pushed =
            List.foldl Array.push Array.empty (List.range 0 41)

        setArr =
            ints |> Array.set 0 1000 |> Array.set 99 2000

        appended =
            Array.append (Array.fromList (List.range 1 34)) (Array.initialize 80 (\i -> i + 100))

        sliced =
            Array.slice 10 50 ints

        repeated =
            Array.repeat 40 7

        functions =
            Array.initialize 40 (\i -> \x -> x + i)

        applied =
            List.map (\i -> Array.get i functions |> Maybe.map (\f -> f 5)) [ 1, 36, 40 ]

        _ =
            Debug.log "ints" (gets [ 5, 35, 99, 100, -1 ] ints)

        _ =
            Debug.log "intLength" (Array.length ints)

        _ =
            Debug.log "floats" (gets [ 5, 35, 41 ] floats)

        _ =
            Debug.log "chars" (gets [ 1, 35, 41 ] chars)

        _ =
            Debug.log "strings" (gets [ 3, 35, 40 ] strings)

        _ =
            Debug.log "pushed" (gets [ 40, 41 ] pushed)

        _ =
            Debug.log "setGet" (gets [ 0, 36, 99 ] setArr)

        _ =
            Debug.log "appended" (gets [ 0, 33, 38 ] appended)

        _ =
            Debug.log "sliced" (gets [ 0, 35, 40 ] sliced)

        _ =
            Debug.log "repeated" (gets [ 0, 35 ] repeated)

        _ =
            Debug.log "functions" applied
    in
    text "done"
